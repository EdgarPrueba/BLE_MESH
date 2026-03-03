# RAK4631 BLE Pseudomesh – PlatformIO Version

Experimental BLE mesh-like protocol built on BLE Advertising using RAK4631 (nRF52840).

This project explores how to implement a lightweight multi-hop communication system without BLE connections.

---

## PROJECT GOALS

This repository evolves in phases:

### Phase 0 – Advertising Pseudomesh (Current)
- Stateless mesh over BLE Advertising
- Manufacturer Specific Data filtering
- TTL-based multi-hop forwarding
- Duplicate detection cache
- Node roles (A → B → C)
- Queue-based forwarding
- Serial debugging + RSSI metrics

### Phase 1 – Optimization
- Remove blocking delay()
- Timer-based scheduling
- Advertising interval tuning
- Scan window tuning
- Delivery metrics
- Controlled retransmission logic

### Phase 2 – Connected BLE (GATT Mesh Prototype)
- Node A connects to B
- B connects to C
- Forwarding via:
    - GATT Write
    - GATT Notify
- Session-based routing
- Basic ACK system

### Phase 3 – Power Optimization
- Sleep between scans
- Duty cycle control
- TX power evaluation
- Scan window optimization
- Real consumption measurement

---

## ARCHITECTURE OVERVIEW

### Logical Topology

```
Node A (Initiator)
            ↓
Node B (Router)
            ↓
Node C (Final Destination)
```

Each node can:
- Send packets
- Receive packets
- Forward packets
- Filter foreign BLE traffic
- Avoid duplicate processing

---

## PACKET FORMAT

Packets are transmitted using BLE Manufacturer Specific Data.

### Layout (9 bytes)

```
[CID_L][CID_H]
[SRC_H][SRC_L]
[DST_H][DST_L]
[MSG_ID]
[TTL]
[DATA]
```

### Structure

```c
struct MeshPacket {
        uint16_t src;
        uint16_t dst;
        uint8_t  msg_id;
        uint8_t  ttl;
        uint8_t  data;
};
```

---

## CORE CONCEPTS

### Company ID Filtering

```c
#define COMPANY_ID 0xBEEF
```

Only packets containing this CID are processed. This isolates the pseudomesh from all other BLE traffic.

### Duplicate Protection

BLE advertising repeats packets multiple times.

To avoid:
- Infinite loops
- Reprocessing
- Forward storms

A circular cache is implemented:

```c
#define SEEN_CACHE_SIZE 10
```

Each entry tracks: `(src, dst, msg_id, timestamp)`

### TTL-Based Forwarding

Each router:
1. Decrements TTL
2. Enqueues packet
3. Forwards outside callback

If TTL reaches 0 → packet dies.

### Forwarding Queue

Forwarding is decoupled from the BLE callback.

```
QUEUE_SIZE = 5
```

Prevents:
- Blocking inside interrupt context
- BLE stack conflicts
- RX/TX collisions

---

## HARDWARE

- RAK4631 WisBlock Core (nRF52840)
- Built-in LED used for TX/RX indication

---

## CURRENT BEHAVIOR

### Node A
- Sends packet every 5 seconds
- TTL = 4
- Increments msg_id and data

### Node B
- Acts as router
- Forwards if TTL > 0

### Node C
- Consumes packet
- LED blink on reception
- No forwarding

---

## PLATFORMIO MIGRATION

### Recommended Folder Structure

```
ble-pseudomesh/
├── platformio.ini
├── README.md
├── src/
│   ├── main.cpp
│   ├── mesh_protocol.cpp
│   ├── mesh_protocol.h
│   ├── mesh_forwarding.cpp
│   ├── mesh_cache.cpp
│   └── roles.cpp
├── include/
│   └── config.h
├── lib/
└── docs/
        ├── architecture.md
        ├── packet_format.md
        └── roadmap.md
```

### Example platformio.ini

```ini
[env:rak4631]
platform = nordicnrf52
board = wiscore_rak4631
framework = arduino

monitor_speed = 115200

build_flags = 
        -D NRF52
```

---

## ROADMAP

### Immediate Improvements (Phase 1)
- Replace delay() with millis-based scheduler
- Separate TX and RX state machines
- Add delivery counter
- Add RSSI averaging
- Add packet loss estimation

### Medium-Term (Phase 2)
- Create GATT service
- Implement:
    - Write characteristic
    - Notify characteristic
- Establish A→B→C tunnel
- Implement ACK

### Long-Term (Phase 3)
- Deep sleep integration
- Power profiling
- Adaptive scan windows
- TX power comparison study

---

## LEARNING OUTCOMES

This project teaches:
- BLE low-level advertising
- Manufacturer data parsing
- Stateless mesh simulation
- Multi-hop forwarding
- Duplicate protection strategies
- Connection-based BLE design (future phase)
- Power-performance tradeoffs

---

## IMPORTANT NOTES

This is **NOT**:
- BLE Mesh standard
- Thread
- Zigbee
- Nordic SoftDevice Mesh

This is an experimental architecture for:
- Educational purposes
- Embedded systems learning
- BLE stack understanding
- Firmware architecture practice

---

## NEXT STEP

Move to Phase 1:
- Remove blocking delays
- Implement timer-based scheduler
- Separate TX and RX states