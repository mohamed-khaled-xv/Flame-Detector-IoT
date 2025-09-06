# ESP32 Flame Sensor with ThingsBoard IoT Integration

This project implements a flame detection system using an **IR flame sensor** connected to an **ESP32**.  
The ESP32 reads the analog sensor value, evaluates flame severity, and drives a **buzzer + LED alarm**.  
It also publishes telemetry and receives remote commands from **ThingsBoard IoT Platform** over MQTT, with HTTP fallback.

---

## 🔧 Features
- Reads analog signal from IR flame sensor (0–5 V scaled down to 0–2.5 V).
- Baseline calibration for stable detection.
- Multi-level flame severity (L0–L3).
- Buzzer/LED alerts:
  - **L0**: slow beep (every 3s)  
  - **L1**: faster beep (every 2s)  
  - **L2**: faster beep (every 1s)  
  - **L3**: continuous alarm  
- Wi-Fi connectivity with auto-reconnect.
- MQTT telemetry to **ThingsBoard Cloud**.
- RPC support for remote control (enable/disable, buzzer, LED override).
- HTTP heartbeat when MQTT is down.

---

## 🛠 Hardware
- ESP32 DevKit
- IR Flame Sensor (analog output)
- Voltage Divider (2 × 10kΩ resistors)
- NPN Transistor + Buzzer
- Status LED

---

## 📡 Telemetry (sent to ThingsBoard)
Example JSON payload:
```json
{
  "seq": 124,
  "V": 1.245,
  "level": 2,
  "period_s": 1.0,
  "buzzer": "ON"
}
