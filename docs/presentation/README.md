# Project presentation

The supplied slide deck is [`lighthouse_project_presentation.pptx`](lighthouse_project_presentation.pptx). It presents Lighthouse as a directional acoustic sprayer: a five-microphone circular array detects an acoustic event, estimates its direction, rotates the mechanism and sprays water toward the source.

The speaker notes distinguish the main five-microphone localization system from a later optional experiment:

- **Main system:** five INMP441 microphones, STM32F411, GCC-PHAT/TDOA/DOA, direction-based turning and water spraying.
- **Optional extension:** a sixth INMP441 connected to an ESP32 recognizes the spoken word “GO” and can trigger spraying. It does not use the five-microphone array or calculate direction.

Keep these two paths separate in project documentation unless their integration is later implemented and tested. The slide deck is preserved as supplied; it is presentation material, not a test report.
