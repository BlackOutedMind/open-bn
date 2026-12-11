# Debugging the PS2 pad port (`myPad`)

bn talks to pads on the PS2 pad ports through the kernel driver
(`/dev/ps2pad<port><slot>`), in the state machine of `myPad::GetData`
(`src/input/mypad.cpp`):

| state | what it does |
|---|---|
| 0 | reads the port state (0 no pad, 1 ready, 2 busy, 3 error) and asks for the pad id |
| 1, 2 | pad id: 4 digital, 7 DualShock 2; anything else goes to 99 |
| 40-42 | digital pad with more modes: asks how many modes, then sets mode 1 (analog) **locked** (`lock = 3`) |
| 70-77 | asks for and enters the pressure-sensitive mode; a pad that refuses it 3 times in a row is used without pressures (state 99) |
| 80-83 | actuator (rumble) layout and values |
| 99 | normal running: reads a packet every frame; a change of the packet mode byte (0x41 digital, 0x73 analog, 0x79 pressure) sends it back to 0 |

Buttons are only read in state 99 (and in state 0 while no pad is seen), so a
pad that never gets through 40-83 looks dead in bn.

## The debug log

```sh
touch /opt0/bn/sysconf/paddebug      # turn it on, then restart bn (bn opens both files as root)
cat /tmp/paddebug.log
rm /opt0/bn/sysconf/paddebug /tmp/paddebug.log   # turn it off
```

The first line names the build date of bn. Then one line per change of state, port state or mode byte:

```
port 0 slot 0: state 81 -> 99, port stat 1, id 7, mode byte 0x79, req stat 1
```

`req stat` is the driver's answer to the step that just finished (0 done,
1 failed, 2 busy; in states 1, 2 and 40 it is the mode info result). The log
stops after 3000 lines so a looping pad cannot fill `/tmp`.
