#!/bin/bash
# demo.sh - drives the full test sequence for the lab report.
# Each section matches one screenshot in Lab11_Report.docx.
# Run:  ./demo.sh          (pauses between sections)
#       ./demo.sh -q       (no pauses, for piping to a file)

PAUSE=1
[ "$1" = "-q" ] && PAUSE=0

banner() {
    echo
    echo "=============================================================="
    echo " $1"
    echo "=============================================================="
}

pause() {
    if [ $PAUSE -eq 1 ]; then
        echo
        read -rp ">>> screenshot this, then press Enter for the next section "
    fi
}

if [ ! -e /dev/iot_sensor ]; then
    echo "/dev/iot_sensor not found. Load the module first:"
    echo "    sudo insmod iot_sensor.ko && sudo chmod 666 /dev/iot_sensor /dev/iot_log"
    exit 1
fi

# ---------------------------------------------------------------- 2
banner "SHOT 2 - device files and kernel version"
uname -r
ls -l /dev/iot_sensor /dev/iot_log
echo
echo "--- module ---"
lsmod | grep iot_sensor
echo
echo "--- dmesg ---"
dmesg | grep iot_sensor | tail -5
pause

# ---------------------------------------------------------------- 3
banner "SHOT 3 - temperature sensor, Celsius (range 0-50)"
./iotctl reset >/dev/null
./iotctl sensor 0
./iotctl units 0
./iotctl read 8
pause

# ---------------------------------------------------------------- 4
banner "SHOT 4 - temperature sensor, Fahrenheit (range moves to 32-122)"
./iotctl units 1
./iotctl read 8
pause

# ---------------------------------------------------------------- 5
banner "SHOT 5 - humidity sensor (range 0-100%)"
./iotctl sensor 1
./iotctl read 8
pause

# ---------------------------------------------------------------- 6
banner "SHOT 6 - pressure sensor (range 900-1100 hPa)"
./iotctl sensor 2
./iotctl read 8
pause

# ---------------------------------------------------------------- 7
banner "SHOT 7 - custom range via IOC_SET_RANGE"
./iotctl sensor 0
./iotctl range 10 30
echo "every reading below must fall inside 10-30:"
./iotctl read 10
pause

# ---------------------------------------------------------------- 8
banner "SHOT 8 - write validation (coding task 2)"
echo "current range is 10-30."
echo
echo "--- a value inside the range ---"
./iotctl write 25
./iotctl read 3
echo
echo "--- values outside the range, both must be rejected ---"
./iotctl write 99
./iotctl write -5
echo
echo "--- non-numeric input, also rejected ---"
./iotctl write hello
echo
echo "--- back to automatic ---"
./iotctl write auto
./iotctl read 3
pause

# ---------------------------------------------------------------- 9
banner "SHOT 9 - simulated sensor failure (5% of reads return -EIO)"
./iotctl sensor 0
./iotctl read 40
pause

# ---------------------------------------------------------------- 10
banner "SHOT 10 - performance counters (coding task 3)"
./iotctl log
pause

# ---------------------------------------------------------------- 11
banner "SHOT 11 - reset ioctl clears log and counters (coding task 1)"
./iotctl reset
echo
echo "--- /dev/iot_log immediately after the reset ---"
./iotctl log
pause

# ---------------------------------------------------------------- 12
banner "SHOT 12 - concurrent access, 6 readers at once"
./iotctl reset >/dev/null
for i in 1 2 3 4 5 6; do
    ( for j in 1 2 3 4 5; do cat /dev/iot_sensor 2>/dev/null; done ) &
done
wait
echo "--- log after 30 concurrent reads ---"
echo "every line must be a complete, well-formed reading:"
echo
./iotctl log
echo
echo "--- malformed entries found (0 expected) ---"
./iotctl log | grep -c -E '^\[[0-9]+ ms\] (Temperature|Humidity|Pressure|ERROR|WRITE)' >/dev/null
./iotctl log | grep -E '^\[' | grep -v -E '^\[[0-9]+ ms\] (Temperature: -?[0-9]+ [CF]|Humidity: [0-9]+%|Pressure: [0-9]+ hPa|ERROR|WRITE)' | wc -l
pause

# ---------------------------------------------------------------- numbers
banner "PERFORMANCE NUMBERS FOR SECTION 4 OF THE REPORT"
./iotctl reset >/dev/null
echo "taking 200 readings..."
./iotctl read 200 | tail -1
echo
./iotctl log | head -8
echo
echo "Copy the four latency/error values above into the Section 4 table."
echo "For the user-side figures, run:  ./dashboard -s 0 -n 30"
pause

banner "SHOT 13 - unload"
echo "run these two by hand, then screenshot:"
echo "    sudo rmmod iot_sensor"
echo "    dmesg | tail -3 ; ls -l /dev/iot_sensor"
echo
echo "and capture the log deliverable BEFORE unloading:"
echo "    ./iotctl log > iot_log_output.txt"
echo
