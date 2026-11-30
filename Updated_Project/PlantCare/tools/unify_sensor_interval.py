"""Set the sensor telemetry period without touching credentials or pump timing."""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
folder = ROOT / 'firmware' / 'sensor_controller'
config = folder / 'Config.h'
sketch = folder / 'sensor_controller.ino'
# Check all expected forms before writing either file.
c = config.read_text(encoding='utf-8')
s = sketch.read_text(encoding='utf-8')
c, count = re.subn(r'(\bsampleMs\s*=\s*)\d+(?:\.\d+)?(?=\s*;)', r'\g<1>2000', c)
if count != 1:
    raise SystemExit('Unexpected Config.h; no files changed.')
s, n = re.subn(r'\bmono\(\)<observeUntil\?10:settings::sampleMs/1000', 'settings::sampleMs/1000', s)
s, m = re.subn(r'\bmono\(\)<observeUntil\?10000:settings::sampleMs', 'settings::sampleMs', s)
if not ((n == 1 and m == 1) or (n == m == 0 and 'j["sample_interval_s"]=settings::sampleMs/1000' in s and 'interval=settings::sampleMs' in s)):
    raise SystemExit('Unexpected sensor_controller.ino; no files changed.')
if 'if(!watering->on()&&(publishSoon||mono()-lastSample>=interval))' not in s:
    raise SystemExit('Expected pump-active publishing guard not found; no files changed.')
generator = ROOT / 'tools' / 'generate_firmware_config.py'
g = None
if generator.exists():
    g = generator.read_text(encoding='utf-8')
    old = "'sampleMs':timing['sample_s']*1000"
    new = "'sampleMs':2000"
    if g.count(old) == 1:
        g = g.replace(old, new)
    elif g.count(new) != 1:
        raise SystemExit('Unexpected generator; no files changed.')
config.write_text(c, encoding='utf-8')
sketch.write_text(s, encoding='utf-8')
if g is not None:
    generator.write_text(g, encoding='utf-8')
print('Sensor source set to 2-second telemetry, except while pump runs. Credentials and watering logic unchanged.')
