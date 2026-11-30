# Bottom-watering setup

The live XIAO starts watering after ten consecutive valid one-second readings below 680 raw. Soil readings from 680 through 819 retain the last known soil condition. Recovery starts at 820. The 5000 ms pulse uses active-HIGH D2/GPIO3. A 3.5-second bench pulse produced a combined scale reading of 77 g with the container. Using an estimated empty-container weight of 17 g gives approximately 60 mL of water, or an estimated 86 mL for a 5-second pulse at the same average flow. Confirm the empty-container weight and measure a tared 5-second dose with the installed tubing before reconnecting it to the tray.

Deploy the cloud update before flashing the sensor so the live backend recognizes the new soaking-timeout status. The integrated PlantFace AMOLED already consumes each condition report through the existing MQTT subscription.

## Flash the sensor

Run from `Updated_Project/PlantCare`. Keep the sensor's existing `firmware/sensor_controller/secrets.h`. If it is missing, copy `secrets.example.h` alongside it and supply the sensor-specific credentials for MQTT. The example values allow an offline build.

```powershell
pio run -e xiao
pio device list
pio run -e xiao -t upload --upload-port COMx
pio device monitor --port COMx --baud 115200
```

Replace `COMx` with the XIAO port. If needed, hold BOOT, tap RESET, release BOOT and list the ports again. Disconnect pump power for the flash and first checks. Verify relay-off behavior on D2/GPIO3 during power-up, reset and bootloader entry. GPIO3 is a strapping pin, so verify the relay input stays inactive when the pin is high impedance. I2C remains on GPIO5/GPIO6.

1. Wet soil and transition readings should keep the relay off. An unplugged probe or raw value outside 500–1100 must keep it off and reset the dry count.
2. At consistent probe depth, confirm ten consecutive readings below 680 start the pulse. With pump power disconnected, measure the GPIO high interval at approximately 5 seconds. Repeat with Wi-Fi disconnected to verify the local ESP32 timer cutoff. Soaking requires at least 5 seconds and three consecutive valid readings at or above 820. Verify the unconfirmed-recovery status at 60 seconds when soil remains below the recovery threshold. Confirm one pulse per boot in both cases.
3. With pump power disconnected, send `S` during a pulse, unplug the probe during a separate pulse, and cut controller power during another pulse. Verify cutoff and persistent lockout for interrupted pulses. Inspect the equipment before clearing a lockout. On this sensor board only, `pio run -e xiao -t erase --upload-port COMx` clears all flash settings and requires reflashing.
4. Collect one measured dose in a graduated container, then observe actual tray watering for 5–10 minutes. The local soil check runs every second. Environmental reads and MQTT telemetry run every 2 seconds throughout the cycle. Verify that the dashboard polls every 2 seconds while visible and the AMOLED receives each accepted telemetry cycle's condition. Verify the probe in both wet and dry media before unattended operation, since a plausible but incorrect low reading can qualify.

## Build and review the cloud change

```powershell
python -m pytest -q tests
npm ci
npm test
g++ -std=c++17 -Wall -Wextra -Werror tests_cpp/bottom_watering.cpp -o bottom-watering-test.exe
./bottom-watering-test.exe
sam validate --lint --template-file template.yaml --region YOUR_REGION
sam build --template-file template.yaml
```

Use `template.yaml`. An AWS IoT rule invokes LiveIngress asynchronously on each live MQTT message. LiveIngress validates the message and writes through the existing DynamoDB state and history transaction. It publishes the existing display condition feed. LiveIngress uses a short DynamoDB lease to serialize state changes and retained MQTT publishes. Contending invocations wait briefly, then use Lambda asynchronous retries if the lease is still busy. Duplicate messages are deduplicated, and older telemetry cannot replace the latest sample.

Both SQS mappings and the heartbeat schedule are disabled. The live path does not enqueue messages. Simulation still queues messages and will need separately approved processing to advance its cloud state. LiveIngress retries function errors twice and expires queued invocations after one hour. Inspect LiveIngress failures and dropped async events in CloudWatch after rollout.

At the prior 266,000 empty receives per day, a 30-day month produced approximately 7.98 million empty receives. At one sample every 2 seconds, direct live ingestion handles about 43,200 telemetry messages per day per device, plus watering events. The cloud dashboard polls every 2 seconds while visible, about 1,800 API requests per active viewer-hour. Include IoT, Lambda, API Gateway and DynamoDB usage in the rollout estimate. Review any buffered simulation messages before separately approved processing. [AWS SQS pricing](https://aws.amazon.com/sqs/pricing/)

After approval to prepare a change set, use `sam deploy --guided --no-execute-changeset` with the existing stack name, region, IoT endpoint and JWT settings. Review the change set for DynamoDB table retention and disabled mappings. Execute only after deployment approval. Queue activation requires separate approval.

Verify the mapping state read-only with `aws lambda list-event-source-mappings --function-name FUNCTION_NAME --region YOUR_REGION --query 'EventSourceMappings[].{State:State,Queue:EventSourceArn}'` for each worker. The IoT MQTT test client can verify messages on `plantcare/team3/pothos1/telemetry` and `plantcare/team3/pothos1/watering/event` with the workers paused.

After authorized deployment, verify that publishing live telemetry updates the cloud dashboard while both SQS mappings remain disabled. Verify one `started` and one terminal event per cycle in authenticated `GET /api/watering?mode=live`. A redelivery should leave one history row per event. Check the watering stage, raw soil and dose duration in Live mode, then toggle to Simulation and confirm that live activity clears. Check the existing `plantcare/team3/pothos1/condition` topic for the display's watering and soaking updates.
