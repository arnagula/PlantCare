from plantcare.contracts import timestamp, utc, condition
from plantcare.profile import default
from plantcare.service import Service
from plantcare.storage import MemoryStore
from aws.demo import snapshot
from tools.scenarios import packet

T=timestamp('2026-11-12T15:00:00.000Z')

def test_live_sequence_and_conflicting_environment():
    for lux,rh in [(1500,60),(142,40)]:
        store=MemoryStore(); published=[]
        app=Service(store,lambda *args: published.append(args),default('live'))
        seq=0
        def send(offset,raw,stage,expected):
            nonlocal seq
            seq+=1; now=T+offset
            s=packet(now,seq,lux=lux,rh=rh)
            s.update(mode='live',device_id='sensor-01',sample_interval_s=2)
            s['soil'].update(raw=raw,calibrated=False,valid=False,pct=None,calibration_id=None)
            s['pump'].update(local_stage=stage,armed=stage=='monitoring',on=stage=='running')
            if stage=='running': s['pump']['active_command_id']='dose-1'
            assert app.handle('telemetry',s,now)['status']=='accepted'
            r=app.get_state(now)
            assert r['state']==expected
            assert snapshot(store.load('live'),now)['condition']==expected
            mqtt=[p[1] for p in published if p[0].endswith('/condition')][-1]
            assert mqtt['state']==expected
            if raw<760:
                assert 'thirsty' in r['issues']
                assert any(d['code']=='thirsty' and d['unit']=='raw' and d['value']==raw for d in r['details'])
            else: assert 'thirsty' not in r['issues']
            return r
        wet='happy' if lux>=1100 else 'low_light'
        for i in range(6): send(i*2,873,'monitoring','happy' if i<5 else wet)
        r=send(12,590,'monitoring','thirsty')
        if lux<1100: assert set(r['issues'])=={'thirsty','low_light','low_humidity'}
        send(14,590,'running','watering')
        send(16,590,'soaking','checking_moisture')
        send(18,759,'soaking','checking_moisture')
        send(20,760,'complete',wet)
