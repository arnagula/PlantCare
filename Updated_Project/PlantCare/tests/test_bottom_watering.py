import base64
from contextlib import nullcontext
import json
from unittest.mock import Mock, patch

from aws import api, demo, handler
from plantcare.contracts import timestamp, utc
from plantcare.profile import default
from plantcare.service import Service
from plantcare.storage import DynamoStore, MemoryStore
from tools.scenarios import packet

NOW = timestamp('2026-11-12T15:00:00.000Z')
PREFIX = 'plantcare/team3/pothos1/'


def live_packet():
    sample = packet(NOW, 1)
    sample.update(mode='live', device_id='sensor-01', boot_id='test-boot')
    sample['soil'] = dict(raw=730, raw_valid=True, calibrated=False, valid=False,
                          pct=None, calibration_id=None)
    sample['pump'].update(local_stage='monitoring', armed=True)
    return sample


def dose(status, seq, **overrides):
    payload = dict(schema=1, mode='live', source='device', device_id='sensor-01',
                   boot_id='test-boot', command_id='test-boot-water', action='water',
                   event_seq=seq, status=status, ts=utc(NOW+seq),
                   pump_on=status=='started', soil_raw=679, reason_code=None)
    if status != 'started':
        payload['actual_duration_ms'] = 5000
    return {**payload, **overrides}


def test_direct_ingress_history_and_dashboard():
    store = MemoryStore()
    publish = Mock()
    app = Service(store, publish, default('live'))
    with patch.dict('os.environ', {'EXPECTED_MODE':'live'}), patch.object(
        handler, 'service', return_value=app
    ), patch.object(handler, 'live_ingestion_lease', return_value=nullcontext()), patch.object(
        handler.time, 'time', return_value=NOW+3
    ):
        def ingest(tail, payload):
            event = dict(source_topic=PREFIX+tail,
                         received_ms=int((NOW+3)*1000),
                         raw_payload=base64.b64encode(json.dumps(payload).encode()).decode())
            with patch.object(handler, 'enqueue') as enqueue:
                result = handler.ingress(event, None)
                enqueue.assert_not_called()
                return result

        assert ingest('telemetry',live_packet())['status']=='accepted'
        start, stop = dose('started',1), dose('completed',2)
        assert ingest('watering/event',start)['status']=='accepted'
        assert app.get_state(NOW+3)['watering']['pump_on'] is True
        assert ingest('watering/event',stop)['status']=='accepted'
        assert ingest('watering/event',stop)['status']=='duplicate'
        late = live_packet()
        late.update(seq=2, ts=utc(NOW-1))
        assert ingest('telemetry',late)['reason']=='out_of_order_time'
        assert app.get_state(NOW+3)['values']['seq']==1

    rows = store.history('live','LOG#',utc(NOW),utc(NOW+3))
    assert [row['status'] for row in rows]==['started','completed']
    snapshot = demo.snapshot(store.load('live'),NOW+3)
    assert snapshot['condition'] == 'checking_moisture'
    assert snapshot['watering']==dict(stage='soaking',last_event=dict(
        status='completed',ts=stop['ts'],actual_duration_ms=5000))
    assert 'test-boot' not in json.dumps(snapshot)
    assert not demo.snapshot(store.load('simulated'),NOW+3).get('watering')
    assert all(not call.args[0].endswith('/command') for call in publish.call_args_list)

def test_live_raw_soil_matches_dashboard_and_mqtt_condition():
    for raw, valid, condition in ((679, True, 'thirsty'), (680, True, 'unknown'),
                                  (819, True, 'unknown'), (820, True, 'happy'),
                                  (None, False, 'unknown')):
        store = MemoryStore()
        publish = Mock()
        app = Service(store, publish, default('live'))
        sample = live_packet()
        sample['soil'].update(raw=raw, raw_valid=valid)
        assert app.handle('telemetry', sample, NOW)['status'] == 'accepted'
        report = next(call.args[1] for call in publish.call_args_list
                      if call.args[0] == PREFIX + 'condition')
        assert report['state'] == condition
        assert demo.snapshot(store.load('live'), NOW)['condition'] == (condition if valid else 'invalid')
        assert report['data_status'] == ('uncalibrated' if valid else 'invalid')
        assert ('soil' in report['invalid_fields']) == (not valid)


def test_fast_live_conditions_follow_each_sample_and_preserve_soil_hysteresis():
    store = MemoryStore()
    publish = Mock()
    app = Service(store, publish, default('live'))
    cases = [(679, 'thirsty'), (680, 'thirsty'), (819, 'thirsty'),
             (820, 'happy'), (819, 'happy'), (680, 'happy'), (679, 'thirsty')]
    for seq, (raw, expected) in enumerate(cases, 1):
        now = NOW + 2 * (seq - 1)
        sample = live_packet()
        sample.update(seq=seq, ts=utc(now), sample_interval_s=2)
        sample['soil'].update(raw=raw, raw_valid=True)
        assert app.handle('telemetry', sample, now)['status'] == 'accepted'
        assert demo.snapshot(store.load('live'), now)['condition'] == expected
    reports = [call.args[1] for call in publish.call_args_list
               if call.args[0] == PREFIX + 'condition']
    assert [(r['source']['seq'], r['state']) for r in reports] == [
        (seq, expected) for seq, (_, expected) in enumerate(cases, 1)]

    now += 2
    sample.update(boot_id='new-boot', seq=1, ts=utc(now))
    sample['soil']['raw'] = 819
    assert app.handle('telemetry', sample, now)['status'] == 'accepted'
    assert demo.snapshot(store.load('live'), now)['condition'] == 'unknown'


def test_fast_live_environment_warns_after_ten_seconds():
    app = Service(MemoryStore(), Mock(), default('live'))
    for offset in range(0, 11, 2):
        sample = live_packet()
        sample.update(seq=offset // 2 + 1, ts=utc(NOW + offset), sample_interval_s=2)
        sample['temperature_c']['value'] = 30
        assert app.handle('telemetry', sample, NOW + offset)['status'] == 'accepted'
        assert ('too_hot' in app.get_state(NOW + offset)['issues']) == (offset == 10)


def test_soaking_timeout_disarms_and_reports_unconfirmed_recovery():
    store = MemoryStore()
    app = Service(store, Mock(), default('live'))
    sample = live_packet()
    sample['sample_interval_s'] = 2
    sample['pump'].update(local_stage='insufficient_moisture', armed=False)
    assert app.handle('telemetry', sample, NOW)['status'] == 'accepted'
    report = app.get_state(NOW)
    assert report['watering']['stage'] == 'DISARMED'
    assert report['state'] == 'thirsty'
    assert 'not confirmed' in report['reason']
    assert demo.snapshot(store.load('live'), NOW)['watering']['stage'] == 'insufficient_moisture'


def test_live_post_dose_samples_are_accepted():
    app = Service(MemoryStore(), Mock(), default('live'))
    sample = live_packet()
    sample['sample_interval_s'] = 10
    sample['pump'].update(local_stage='soaking', armed=False)
    assert app.handle('telemetry',sample,NOW)['status']=='accepted'
    assert app.get_state(NOW+30)['data_status']=='uncalibrated'
    assert app.get_state(NOW+61)['data_status']=='stale'


def test_bad_events_and_cloud_commands_are_rejected():
    app = Service(MemoryStore(), Mock(), default('live'))
    for changes in ({'soil_raw':65535}, {'boot_id':'other'}, {'pump_on':False},
                    {'soil_raw':True}, {'soil_raw':680}, {'mode':'simulated'}):
        assert app.handle('event',dose('started',1,**changes),NOW+3)['status']=='rejected'
    assert app.handle('request',dict(action='water',request_id='req'),NOW)['reason']=='local_control_only'
    request = dict(rawPath='/api/watering', body='{"request_id":"req"}',
                   requestContext={'http':{'method':'POST'},
                                   'authorizer':{'jwt':{'claims':{'sub':'test'}}}})
    with patch.object(api,'service',return_value=app), patch.object(api,'enqueue') as enqueue:
        assert api.handler(request,None)['statusCode']==409
        enqueue.assert_not_called()


def test_live_lease_retries_and_releases_after_handler_failure():
    import pytest

    class Busy(Exception):
        pass

    db = Mock()
    db.exceptions.ConditionalCheckFailedException = Busy
    db.put_item.side_effect = [Busy(), None, None]
    with patch.object(handler.time, 'sleep') as pause, pytest.raises(ValueError, match='failed'):
        with handler.live_ingestion_lease(DynamoStore(db, 'History')):
            raise ValueError('failed')
    pause.assert_called_once_with(0.2)
    acquired, released = [call.kwargs for call in db.put_item.call_args_list[-2:]]
    assert acquired['Item']['sk']=={'S':'INGRESS_LEASE'}
    assert released['Item']['owner']==acquired['Item']['owner']
    assert released['Item']['expires']=={'N':'0'}
    assert released['ConditionExpression']=='#owner = :owner'


def test_template_keeps_pollers_disabled():
    with open('template.yaml',encoding='utf-8') as template:
        resources = json.load(template)['Resources']
    live = resources['LiveIngress']['Properties']
    assert 'ReservedConcurrentExecutions' not in live
    assert 'timestamp() AS received_ms' in live['Events']['Topic0']['Properties']['Sql']
    assert all(statement['Action'] != 'sqs:SendMessage'
               for policy in live['Policies'] for statement in policy['Statement'])
    for worker in ('LiveWorker','SimWorker'):
        assert resources[worker]['Properties']['Events']['Queue']['Properties']['Enabled'] is False
    assert resources['Heartbeat']['Properties']['Events']['Pulse']['Properties']['Enabled'] is False


def test_dashboard_matches_amoled_watering_and_freshness_precedence():
    from plantcare.service import display_condition
    store = MemoryStore()
    app = Service(store, Mock(), default('live'))
    sample = live_packet()
    assert app.handle('telemetry', sample, NOW)['status'] == 'accepted'
    for status, seq, expected in [('started', 1, 'watering'), ('completed', 2, 'checking_moisture')]:
        assert app.handle('event', dose(status, seq), NOW+seq)['status'] == 'accepted'
        report = app.get_state(NOW+seq)
        public = demo.snapshot(store.load('live'), NOW+seq)
        assert public['condition'] == display_condition(report) == expected
        assert public['issues'] == report['issues']
    assert demo.snapshot(store.load('live'), NOW+1000)['condition'] == 'stale'


def test_display_precedence_matches_plantface_parser():
    from plantcare.service import display_condition
    for status, pump, state, expected in [
        ('stale', True, 'watering_fault', 'stale'),
        ('invalid', True, 'watering_fault', 'watering'),
        ('invalid', False, 'watering_fault', 'invalid'),
        ('ok', False, 'watering_fault', 'watering_fault'),
        ('ok', False, 'low_humidity', 'low_humidity'),
        ('ok', False, 'too_hot', 'too_hot'),
    ]:
        assert display_condition(dict(data_status=status, state=state, watering={'pump_on': pump})) == expected


def test_dashboard_preserves_multiple_environmental_issues():
    store = MemoryStore()
    app = Service(store, Mock(), default('simulated'))
    for seq in range(1, 8):
        now = NOW + (seq-1)*2
        assert app.handle('telemetry', packet(now, seq, temp=35, rh=20, lux=50), now)['status'] == 'accepted'
    report = app.get_state(now)
    public = demo.snapshot(store.load('simulated'), now, 'simulated')
    assert public['condition'] == report['state'] == 'too_hot'
    assert set(public['issues']) == set(report['issues']) == {'too_hot', 'low_light', 'low_humidity'}
