from copy import deepcopy
from plantcare.profile import default
from plantcare.engine import Engine
from plantcare.service import Service
from plantcare.storage import MemoryStore
from plantcare.contracts import timestamp
from aws.demo import snapshot
from tools.scenarios import packet

T = timestamp('2026-11-12T15:00:00.000Z')

def test_shared_policy_even_with_old_saved_profile():
    for mode in ('live', 'simulated'):
        for label in ('normal', 'demo'):
            profile = default(mode)
            profile['timing']['normal'].update(light_s=1800, humidity_s=1800, temperature_s=300)
            store = MemoryStore()
            published = []
            app = Service(store, lambda *args: published.append(args), profile)
            for i in range(6):
                now = T + i*2
                sample = packet(now, i+1, lux=151, rh=43, profile=label)
                sample['sample_interval_s'] = 2
                if mode == 'live':
                    sample.update(mode=mode, device_id='sensor-01')
                    sample['soil'].update(raw=873, calibrated=False, valid=False, pct=None, calibration_id=None)
                    sample['pump'].update(local_stage='monitoring', armed=True)
                assert app.handle('telemetry', sample, now)['status'] == 'accepted'
                report = [p[1] for p in published if p[0].endswith('/condition')][-1]
                expected = 'happy' if i < 5 else 'low_light'
                assert report['state'] == expected
                assert snapshot(store.load(mode), now, mode)['condition'] == expected
            assert report['issues'] == ['low_light', 'low_humidity']
            assert app.get_state(now+15)['data_status'] != 'stale'
            assert app.get_state(now+15.01)['data_status'] == 'stale'

def test_legacy_live_sensor_still_accepted():
    engine = Engine(default('live'))
    for i in range(2):
        now = T+i*60
        sample = packet(now,i+1,lux=151,profile='normal')
        sample.update(mode='live',device_id='sensor-01',sample_interval_s=60)
        sample['soil'].update(raw=873,calibrated=False,valid=False,pct=None,calibration_id=None)
        sample['pump'].update(local_stage='monitoring', armed=True)
        report=engine.update(sample,now)
    assert report['state']=='low_light'
    assert engine.timeout()==180
