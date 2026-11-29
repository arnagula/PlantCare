# Bench and deployment verification

## Verified for this submission

| Check | Observed result |
| --- | --- |
| XIAO local watering trigger | Ten consecutive dry readings triggered the relay during the pump-disconnected bench test. |
| Relay cutoff | The relay switched off after approximately 1.5 seconds. AWS recorded a completed 1,500 ms event. |
| Live data path | Real XIAO telemetry arrived over Wi-Fi and appeared on the cloud dashboard. A fresh retained MQTT condition message was verified for the display feed. |
| Automated tests | The submission snapshot passed 221 Python tests. Tests cover valid environmental warnings when soil percentage is uncalibrated. |

The cloud environmental warning fix was deployed. The Live feed was stale during the deployment check, so a physical alert on the AMOLED still needs verification.

## Hardware checks to complete

- Confirm the active-HIGH relay stays off during power-up and reset on D2/GPIO3. The I²C bus uses GPIO5/GPIO6. Expected addresses are soil 0x36, temperature and humidity 0x44, and light 0x10.
- Record dry and wet raw values in the same mix at a consistent insertion depth. The dashboard percentage is an estimate using 713 and 915 raw as references.
- Collect and measure a powered 1.5-second dose with the installed tubing. The estimated 24 mL is based on 16 mL/s. Record the measured volume separately.
- With pump power disconnected, record probe unplug and recovery, stop during a pulse, and loss of power during a pulse. An interrupted pulse can leave a persistent fault marker. Follow the recovery steps in the [bottom-watering guide](BOTTOM_WATERING.md).
- Verify the physical AMOLED using Camilo's PlantFace firmware. Record which expressions appear and how long they take to update. The repository contains the bridge and compile harness.
- Rehearse the submitted demo steps with the team. Label local simulations and record measured latency or data completeness only for runs with supporting evidence.

For new tests, record the date, firmware revision, setup, expected result, and observed result.
