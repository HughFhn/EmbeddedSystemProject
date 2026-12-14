# Commands

Run from an ESP-IDF terminal. Find ports with `ls /dev/ttyUSB*`. Exit the monitor with Ctrl+].

## Flash and monitor
```sh
cd tag_esp && idf.py -p /dev/ttyUSB1 flash monitor        # each tag
cd machine_esp && idf.py menuconfig                       # Machine MQTT: enable, hotspot name, password
cd machine_esp && idf.py -p /dev/ttyUSB0 flash monitor    # machine
idf.py -p /dev/ttyUSB0 monitor                            # monitor only
```

## MQTT
```sh
mosquitto_sub -h alderaan.software-engineering.ie -t 'sd/#' -v                     # watch status, events, online
mosquitto_pub -h alderaan.software-engineering.ie -t sd/arm1/cmd -q 1 -m STOP      # remote stop
mosquitto_pub -h alderaan.software-engineering.ie -t sd/arm1/cmd -q 1 -m RESUME    # clears a remote stop only
```

Dashboard: http://alderaan.software-engineering.ie:3300 (`sd-uptime`)
