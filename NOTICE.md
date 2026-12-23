# Frank CLI — research and attribution

Frank is an independent Windows implementation based on Microsoft’s
[FreeHand research paper](https://arxiv.org/abs/2612.02442) and
[FreeHand source code](https://github.com/microsoft/FreeHand/tree/200c7d95865d81901c6dc2d9a33a64de433e7803).
It uses Microsoft’s base prompt and adapts the minimal agent loop, editable
transcript, usage meter and context management for native C++ and Windows.
See [the comparison notes](research/fidelity.md) for what was tested and what differs.
The project is not affiliated with or endorsed by Microsoft.

## Licensing

- Frank CLI is distributed under the [MIT license](LICENSE).
- Microsoft FreeHand: Copyright (c) Microsoft Corporation. The original MIT notice
  is retained in `src/prompts/Microsoft-FreeHand-LICENSE.txt`.
- The checkpoint templates retain the upstream pi-mono credit and MIT notice in
  `src/prompts/pi-mono-LICENSE.txt`.
- The Windows package includes both notices above and `nlohmann-json-LICENSE.txt`
  alongside the executable. Dependencies retain their respective licenses.

## Mascot

The illustration is original fan art of Frank Reynolds from *It’s Always Sunny in
Philadelphia*. The MIT software license grants no rights to the underlying
character, series, or third-party marks. No endorsement by the show, its cast,
or its rights holders is implied.
