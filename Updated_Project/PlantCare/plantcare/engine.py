"""Serializable sample-driven persistence and hysteresis, with explicit wall-clock ticks."""
import copy
import datetime as dt
from zoneinfo import ZoneInfo
from .contracts import telemetry, timestamp, require, LOCAL_SOIL_DRY_RAW, LOCAL_SOIL_WET_RAW
from .profile import (validate, calibrated, ENVIRONMENT_PERSISTENCE_S,
                      ENVIRONMENT_CLEAR_S, TELEMETRY_INTERVAL_S, FRESHNESS_S)

RULES = {
 'too_wet':('soil','wet_enter_pct','wet_exit_pct',1,'wet_s','%','Allow soil to dry; inspect drainage'),
 'thirsty':('soil','dry_enter_pct','dry_exit_pct',-1,'dry_s','%','Check soil and water if qualified'),
 'too_cold':('temperature_c','cold_enter_c','cold_exit_c',-1,'temperature_s','C','Move away from cold drafts'),
 'too_hot':('temperature_c','hot_enter_c','hot_exit_c',1,'temperature_s','C','Move away from heat sources'),
 'low_light':('light_lux','light_enter_lux','light_exit_lux',-1,'light_s','lux','Move to brighter indirect light'),
 'low_humidity':('humidity_pct','humidity_enter_pct','humidity_exit_pct',-1,'humidity_s','%RH','Increase nearby humidity')}

def empty_rule():
    return {'active':False,'enter':None,'clear':None}

def local_observation_sample(sample):
    return (sample['mode']=='live' and 'local_stage' in sample['pump']
            and sample['sample_interval_s']==10)

class Engine:
    def __init__(self, profile, state=None):
        self.profile=validate(profile)
        self.state=copy.deepcopy(state) if state else dict(sample=None,received_at=None,retired_boots=[],rules={k:empty_rule() for k in RULES})
    def dump(self):
        return copy.deepcopy(self.state)
    def night(self,t):
        p=self.profile
        if 'demo_daylight' in p:
            return not p['demo_daylight']
        hour=dt.datetime.fromtimestamp(t,ZoneInfo(p['timezone'])).hour
        return hour>=20 or hour<8
    def reset(self):
        self.state['rules']={k:empty_rule() for k in RULES}
    def timeout(self,sample=None):
        s=sample or self.state['sample']
        if not s: return FRESHNESS_S
        if s['sample_interval_s']==TELEMETRY_INTERVAL_S: return FRESHNESS_S
        if local_observation_sample(s): return 60
        t=self.profile['timing'][s['profile']]
        return t['fast_stale_s'] if s['sample_interval_s']==t['fast_sample_s'] else t['stale_s']
    def values(self,s):
        return {**{k:s[k]['value'] if s[k]['valid'] else None for k in ('temperature_c','humidity_pct','light_lux')},'soil':s['soil']['pct'] if calibrated(self.profile,s) else None}
    def update(self,s,now):
        telemetry(s,self.profile['mode'],now)
        require(s['device_id']==('sensor-01' if s['mode']=='live' else 'sim-sensor-01'),'device_id')
        timing=self.profile['timing'][s['profile']]
        require(s['sample_interval_s'] in (timing['sample_s'],timing['fast_sample_s'])
                or s['sample_interval_s']==TELEMETRY_INTERVAL_S
                or (s['mode']=='live' and s['sample_interval_s']==60)
                or local_observation_sample(s), 'sample_interval')
        old=self.state['sample']; t=timestamp(s['ts'])
        if old:
            prev=timestamp(old['ts'])
            require(t>prev,'out_of_order_time')
            if old['boot_id']==s['boot_id']:
                require(s['seq']>old['seq'],'out_of_order_seq')
            else:
                require(s['boot_id'] not in self.state['retired_boots'],'retired_boot')
                self.state['retired_boots'].append(old['boot_id']); self.reset()
                self.state.pop('local_soil', None)
            if old['profile']!=s['profile'] or old['sample_interval_s']!=s['sample_interval_s'] or t-prev>1.5*old['sample_interval_s']:
                # A gap interrupts pending timers; unknown data also clears active assessment.
                self.reset()
        self.state.update(sample=copy.deepcopy(s),received_at=now)
        if now-t>self.timeout(s):
            self.reset(); return self.assess(now)
        if self.uses_local_soil(s) and s['soil']['raw_valid']:
            raw = s['soil']['raw']
            if raw < LOCAL_SOIL_DRY_RAW:
                self.state['local_soil'] = 'thirsty'
            elif raw >= LOCAL_SOIL_WET_RAW:
                self.state['local_soil'] = 'happy'
        values=self.values(s)
        for code,(metric,enter,clear,direction,duration,unit,advice) in RULES.items():
            r=self.state['rules'][code]; value=values[metric]
            enter_s = timing[duration] if metric=='soil' else ENVIRONMENT_PERSISTENCE_S
            clear_s = timing['clear_s'] if metric=='soil' else ENVIRONMENT_CLEAR_S
            if value is None or (code=='low_light' and self.night(t)):
                self.state['rules'][code]=empty_rule(); continue
            thresholds=self.profile['soil'] if metric=='soil' else self.profile['thresholds']
            if r['active']:
                qualifies=(value-thresholds[clear])*direction<0
                r['enter']=None
                if not qualifies: r['clear']=None
                elif r['clear'] is None: r['clear']=t
                elif t-r['clear']>=clear_s: self.state['rules'][code]=empty_rule()
            else:
                qualifies=(value-thresholds[enter])*direction>0
                r['clear']=None
                if not qualifies: r['enter']=None
                elif r['enter'] is None: r['enter']=t
                elif t-r['enter']>=enter_s: r.update(active=True,enter=None)
        return self.assess(now)
    @staticmethod
    def uses_local_soil(sample):
        return (sample['mode']=='live' and 'local_stage' in sample['pump']
                and not sample['soil']['calibrated'])

    def local_soil_condition(self):
        sample = self.state['sample']
        if not sample or not self.uses_local_soil(sample) or not sample['soil']['raw_valid']:
            return None
        # Stored samples from prior releases can establish state outside the band.
        raw = sample['soil']['raw']
        if raw < LOCAL_SOIL_DRY_RAW:
            return 'thirsty'
        if raw >= LOCAL_SOIL_WET_RAW:
            return 'happy'
        return self.state.get('local_soil')

    def assess(self,now):
        s=self.state['sample']
        stale=s is None or now-timestamp(s['ts'])>self.timeout(s) or now<timestamp(s['ts'])-5
        if stale: self.reset()
        elif self.night(now): self.state['rules']['low_light']=empty_rule()
        values=self.values(s) if s else {k:None for k in ('soil','temperature_c','humidity_pct','light_lux')}
        invalid=[k for k,v in values.items() if v is None]
        status='stale' if stale else ('invalid' if any(k!='soil' for k in invalid) or (s['soil']['calibrated'] and not s['soil']['valid']) else ('uncalibrated' if 'soil' in invalid else 'ok'))
        local_raw = None
        if s and not stale and self.uses_local_soil(s):
            if s['soil']['raw_valid']:
                local_raw = s['soil']['raw']
                if 'soil' in invalid:
                    invalid.remove('soil')
            else:
                status = 'invalid'
        issues=[k for k,r in self.state['rules'].items() if r['active'] and not stale]
        # Raw fallback is a real soil issue for display priority, not calibrated pump control.
        raw_dry = local_raw is not None and self.local_soil_condition() == 'thirsty'
        if raw_dry and 'thirsty' not in issues:
            issues.insert(0, 'thirsty')
        details=[]
        for code in issues:
            if code == 'thirsty' and raw_dry:
                details.append(dict(code=code,value=local_raw,unit='raw',threshold=LOCAL_SOIL_DRY_RAW,
                                    recommendation='Check soil and water if needed'))
                continue
            metric,enter,_,_,_,unit,advice=RULES[code]
            thresholds=self.profile['soil'] if metric=='soil' else self.profile['thresholds']
            details.append(dict(code=code,value=values[metric],unit=unit,threshold=thresholds[enter],recommendation=advice))
        if issues and status in ('ok', 'uncalibrated'):
            state = issues[0]
            mood = 'sad' if any(k in issues for k in ('too_wet','thirsty','too_hot','too_cold')) else 'regular'
            reason = ', '.join(issues)
        elif status == 'uncalibrated' and local_raw is not None:
            soil_state = self.local_soil_condition()
            if soil_state == 'thirsty':
                state, mood, reason = 'thirsty', 'sad', 'Soil has not reached the wet recovery threshold'
            elif soil_state == 'happy':
                state, mood, reason = 'happy', 'happy', 'Soil moisture is sufficient'
            else:
                state, mood, reason = 'unknown', 'regular', 'Soil is in the transition range'
        elif status == 'ok':
            state, mood, reason = 'happy', 'happy', 'No active issues'
        else:
            state, mood, reason = 'unknown', 'regular', 'Measurements ' + status
        return dict(data_status=status,invalid_fields=invalid,state=state,mood=mood,
                    issues=issues,details=details,reason=reason[:119])
