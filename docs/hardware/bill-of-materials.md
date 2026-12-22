# Hardware inventory and bill of materials

This inventory separates parts explicitly identified in the supplied project files from parts whose exact model or specification has not yet been recorded. It is intentionally conservative: an unknown part number is left unknown rather than guessed. A machine-readable copy is available in [`bill-of-materials.csv`](bill-of-materials.csv).

## Identified hardware

| Item | Quantity | Identified part / model | Role | Evidence / note |
|---|---:|---|---|---|
| Microcontroller board | 1 | STM32F411CEU6 Black Pill | Main five-microphone acquisition and processing controller | CubeMX `.ioc`, firmware project and board reference image |
| Digital MEMS microphone | 5 | INMP441 | Main circular microphone array | Firmware comments, channel map and project presentation |
| Optional controller | 1 | ESP32 family; exact board not specified | Separate sixth-microphone “GO” voice-trigger experiment / serial audio-capture path | Presentation speaker notes and supplied `record_audio.py` serial protocol |

## Parts requiring confirmation

| Item | Role in the presented system | Information still needed |
|---|---|---|
| Stepper motor | Rotate the sprayer / sensor assembly | Manufacturer, model, rated voltage/current, step angle and wiring |
| Stepper driver | Drive the stepper motor | Exact driver model, current setting and microstepping configuration |
| Water pump | Produce the spray | Pump model, rated voltage/current, flow and pressure |
| Pump driver / switching stage | Switch pump power from controller logic | Exact transistor, MOSFET, relay or driver module and protection components |
| Power system | Supply controller, microphones, actuator and pump | Battery or supply model, voltage rails, current capacity and grounding scheme |
| Mechanical assembly | Hold the microphone array and direct the spray | Dimensions, material, mounting coordinates and actuator coupling |

## Notes

- The stepper and pump are represented in the saved firmware and in the project presentation, but the supplied files do not establish their exact hardware part numbers or complete wiring.
- The optional ESP32/“GO” path is separate from five-microphone TDOA/DOA. Do not merge the two in the bill of materials unless the hardware is physically integrated and documented.
- Add manufacturer part numbers, datasheet links, quantities actually used, supplier references and designators when the physical build is inspected.
- Before publishing a completed BOM, verify that it reflects the hardware actually assembled, not merely the parts mentioned in source code or slides.
