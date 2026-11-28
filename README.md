# Plant Care Companion

Team 3 · ECE/CSC 571

PlantCare monitors a golden pothos with a XIAO ESP32-S3, a web dashboard, and a PlantFace AMOLED display bridge. The XIAO controls live bottom watering locally.

| Start here | Contents |
| --- | --- |
| [Report handoff for Cristian](#report-handoff-for-cristian) | Report requirements, team evidence checklist, and source references |
| [Current PlantCare project](Updated_Project/PlantCare/README.md) | Firmware, cloud backend, dashboard, tests, and local preview |
| [Bottom-watering setup](Updated_Project/PlantCare/docs/BOTTOM_WATERING.md) | Flashing, bench checks, and approved cloud rollout |
| [PlantFace AMOLED bridge](Updated_Project/PlantCare/firmware/display/README.md) | Integration with the separate PlantFace GUI project |
| [24-hour data collection](Data_Collection/PlantCare_24Hour_Log/README.txt) | Standalone acquisition sketch and serial logger |
| [Historical evidence](Updated_Project/PlantCare/evidence/README.md) | Test logs, prototype code, and earlier setup notes |

Run build and test commands from `Updated_Project/PlantCare`. Use its `template.yaml` for AWS change-set review. It defines direct Live ingestion and keeps both SQS mappings disabled. Deployment requires separate approval.

## Report handoff for Cristian

CSC/ECE 571 · Fall 2026 · Team 3

The team leader submits the final report PDF, code, and slides through Moodle by **Monday, November 30, 2026 at 11:45 p.m. ET**. Submit one MP4 containing the 10-minute presentation and demo footage on November 30 as well. Use the instructor's Project Instructions-571 PDF for the formal requirements and the team's submitted 30-step plan for demo numbering.

### Report layout

- **Page 1** — Course title, submission date, and every team member's full name.
- **Page 2** — Contribution table. Agree as a team on the component weights and each member's actual contribution. Component weights add up to 100%, each component row adds up to 100% across members, and the final weighted member totals add up to 100%.
- **Report body** — Up to six US Letter pages beyond pages 1 and 2. Use two columns, 10-point type, and one-inch margins. Submit as PDF. Use team-produced prose, diagrams, charts, and tables.

Contribution table columns: component, weight, Anish, Pranav, Cristian, Camilo. Suggested rows: system design, hardware and firmware, algorithms, cloud and storage, dashboard and AMOLED, testing and debugging, report and presentation. Compute each member's total as the sum of each component weight multiplied by their share of that component. Fill this in together.

### Required report sections

| Section | What to cover |
| --- | --- |
| Introduction | Objective, golden pothos use case, and why sensing and local actuation are useful. |
| Design | Draw the whole system and explain each block. Include sensor inputs, the XIAO control path, MQTT telemetry and events, Lambda and DynamoDB, dashboard, and the separate AMOLED client. List user settings and distinguish build-time firmware constants, AWS configuration, and dashboard controls. |
| Implementation | State the languages and tools, and briefly describe each authored source file. Use the code map below to start the inventory. Explain the dry confirmation, relay cutoff, invalid-data handling, direct Live ingestion, duplicate detection, and dashboard freshness. |
| Results and Discussion | Use captioned team-produced charts or tables and cite each in the text. Explain what was tested, how it was measured, the result, and limitations. Distinguish physical tests, cloud tests, and simulations. |
| Related Work and References | Cite the datasheets, AWS documentation, libraries, plant-care sources, and prior work actually used. Give webpage titles and URLs. Credit reused code and assets. |

### Architecture and settings to document

- **Hardware** — XIAO ESP32-S3, STEMMA soil probe, SHT31 temperature and humidity sensor, VEML7700 light sensor, active-HIGH relay on D2/GPIO3, and a separate Waveshare AMOLED client. I²C uses GPIO5 and GPIO6.
- **Live watering** — The XIAO samples soil once per second. Ten consecutive valid readings below 760 raw trigger one 1.5-second pulse per boot, followed by a 60-second soak. The relay cutoff remains local when networking is unavailable. Normal telemetry is once per minute and post-dose telemetry is every ten seconds for ten minutes.
- **Soil display** — The dashboard estimates a relative percentage from 713 dry and 915 wet. Probe depth affected the bench readings. Live soil status is Thirsty below 760 raw and Happy at or above 760 when the overall assessment is unavailable. The estimated percentage is for display, and live watering decisions use the raw reading.
- **Live cloud** — XIAO MQTT → AWS IoT Core rule → Lambda → DynamoDB → public dashboard. Lambda also publishes a retained MQTT condition message for the AMOLED. Both SQS mappings and the old heartbeat are disabled. The dashboard polls every 30 seconds while visible.
- **User settings** — Wi-Fi and IoT credentials live in the ignored device settings file. Record parameter names only. The TA can use Live/Simulation and select measurement cards. Local simulator runs accept the documented `--no-rise` option. Use the local simulator for graded simulation clips because the cloud Simulation worker is paused.

### Evidence to collect from the team

| Lead | Send to Cristian | Status to state accurately |
| --- | --- | --- |
| Anish · Steps 1–7 | Hardware photo, input wiring, dry/wet raw readings at consistent depth, light cover/uncover clip, and relay timing. Include probe disconnect/recovery if recorded. | The relay pulse was bench-observed and recorded as 1,500 ms. Include delivered water volume only if the team measures it. |
| Pranav · Steps 8–14 | One MQTT packet matched to its DynamoDB record, a history API result, one watering event, and any measured latency or reconnection evidence. | Live Wi-Fi telemetry, storage, and the condition feed were verified. Step 12 is locally triggered watering followed by a cloud event. Present timing and reconnection as measured only when backed by a test. |
| Cristian · Steps 15–22 | Profile thresholds, soil and environmental decision rules, successful and no-rise traces, and evidence for hysteresis, night suppression, or issue priority. | Label simulated outputs. The simulated no-rise fault reports insufficient rise as a diagnostic clue. |
| Camilo · Steps 23–30 | Cloud dashboard capture, physical AMOLED clip, final PlantFace source, and any measured screen latency. | The repository includes the display bridge and compile harness. Confirm which expressions run on the physical display before claiming them. |

Suggested results figures: raw soil readings by documented probe depth, relay duration and event evidence, and a table of verified live versus simulated outcomes. Include loads or delays only when supported by measurements. A cloud sample observed during verification was 22.1 °C, 64.2% RH, 0.9 lux, and 721 raw soil. Use a fresh capture with its timestamp if the report needs a traceable figure.

### Code and evidence links

- [TA README](Updated_Project/PlantCare/README.md) — Environment, run commands, output interpretation, and deployed dashboard link.
- [Sensor firmware](Updated_Project/PlantCare/firmware/sensor_controller) and [shared firmware](Updated_Project/PlantCare/firmware/shared) — Acquisition, relay, MQTT, and control state.
- [PlantFace bridge](Updated_Project/PlantCare/firmware/display/README.md) and [compile harness](Updated_Project/PlantCare/firmware/display_compile) — Interface to Camilo's GUI.
- [AWS handlers](Updated_Project/PlantCare/aws), [PlantCare backend](Updated_Project/PlantCare/plantcare), [Live profile](Updated_Project/PlantCare/profiles/live.json), and [deployment template](Updated_Project/PlantCare/template.yaml).
- [Dashboard code](Updated_Project/PlantCare/dashboard), [telemetry example](Updated_Project/PlantCare/contracts/telemetry.json), and [condition example](Updated_Project/PlantCare/contracts/condition.json).
- [Success trace](https://github.com/arnagula/PlantCare/blob/chore/course-submission/Updated_Project/PlantCare/samples/simulation_success.json), [no-rise trace](https://github.com/arnagula/PlantCare/blob/chore/course-submission/Updated_Project/PlantCare/samples/simulation_no_rise.json), and [current tests](Updated_Project/PlantCare/tests). The submitted code snapshot passed 220 Python tests.
- [Bottom-watering runbook](Updated_Project/PlantCare/docs/BOTTOM_WATERING.md) — Hardware checks, AWS rollout, and MQTT verification.
- [Historical evidence index](Updated_Project/PlantCare/evidence/README.md) — Earlier results for context. Use the current code and this handoff for final architecture and test claims.

For the final video, use the accepted demo order. Flag the submitted Pi and LED-matrix substitutions and steps 12, 26, 27, and 28 for the team leader to clarify. The current public dashboard shows recent charts and the latest watering event. Use the authenticated history API for stored time windows. Watering markers, an all-issues panel, and a live manual watering button are outside the current public UI.
