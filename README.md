# PIC_ETH

A small Ethernet controller that takes its power from the network cable. The board is 55 x 59 mm and has its own DIN-rail enclosure.

![Board in its enclosure](images/1_inside_view.png)

> **Status: prototype design, not yet tested on hardware.** The board, firmware and enclosure are designed and
> simulated. The first assembled boards are the next step.

## Hardware (Rev C)

- PIC32MZ2048EFH064 at 200 MHz
- 10/100 Ethernet, LAN8742A PHY (RMII)
- Power over Ethernet (802.3af) or USB-C
- Two 16-pole push-in terminal blocks with 20 I/O pins, 11 of them analog-capable
- 6-layer PCB, parts on both sides

![Board](images/2_board.png)

### Routing

Altium Designer view with the top layer active. The bright green areas are open design-rule flags (see the open items).

![PCB routing in Altium](images/5_routing_altium.png)

## Enclosure

62.9 x 64.0 x 25.9 mm (31.6 mm deep with the DIN clip). It clips onto a 35 mm DIN rail or screws to a panel.
In simulation, the lid holds a 250 N press with a safety factor of 1.39.

![Front label](images/3_front_label.png)

## Firmware and software

- Bare-metal C firmware, no RTOS: ARP, ICMP, UDP and DHCP, with a JSON command protocol
- USB virtual COM port with the same commands and a text terminal
- Windows GUI, Python library and command-line tool, and a C DLL
- A board simulator, so you can try the tools without hardware

Try it from the `5-Software` folder, in two windows:

```
py tools\sim_board.py
py GUI\pic_eth_gui.py --sim
```

## Folders

| Folder | Contents |
|---|---|
| [2-PCB](2-PCB) | Altium project, schematic PDF, Rev C manufacturing files |
| [3-Mechanical/Enclosure](3-Mechanical/Enclosure) | STEP and STL files, drawings |
| [5-Software/Fimware](5-Software/Fimware) | Firmware source and ready-built hex |
| [5-Software/GUI](5-Software/GUI) | Windows control program |
| [5-Software/tools](5-Software/tools) | Python library, command line, simulator |
| [5-Software/DLL](5-Software/DLL) | C library with C, C# and Python examples |
| [5-Software/Docs](5-Software/Docs) | Firmware manual, USB specification |

## Open items before production

- Two PoE isolation gaps are 1.48 mm against a 2 mm rule. A 1500 V hipot test is needed.
- In simulation, R7 runs above its temperature limit at full PoE load. It must be measured.
- Altium still reports 16 switch-node spacing flags and 18 clearance flags at J2.
- C49 sees 2.14 kV in simulation against a 2 kV rating.
- The USB VID/PID is a placeholder.
- The UDP protocol has no authentication. Use it on a trusted network only.

Tools: Altium Designer, SOLIDWORKS, SimLab, MPLAB XC32.

Designed by Idan Gida.
