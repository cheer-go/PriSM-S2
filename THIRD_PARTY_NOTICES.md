# Third-party software

The real-crypto targets use the existing libOTe / cryptoTools / coproto / macoro
installation, system libsodium, and the provided volePSI Paxos OKVS headers.
They do not link ABY or the older OTExtension code bundle.

The bundled Paxos headers and their [original license](third_party/volepsi/LICENSE)
are retained without modification. Other dependencies are obtained separately.

## volePSI / Paxos (MIT)

Copyright 2022 Visa

Permission is hereby granted, free of charge, to any person obtaining a copy of this
software and associated documentation files (the "Software"), to deal in the
Software without restriction, including without limitation the rights to use,
copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the
Software, and to permit persons to whom the Software is furnished to do so,
subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

## libOTe (MIT)

Copyright 2016 Peter Rindal

The MIT permission and disclaimer reproduced above apply to libOTe with this
copyright notice. See `LICENSE` in the upstream libOTe source.

## cryptoTools (MIT / Unlicense)

Copyright 2021 Peter Rindal

cryptoTools is dual-licensed under MIT or Unlicense. The MIT permission and
disclaimer reproduced above apply with this copyright notice. Full license:
`LICENSE` in the upstream cryptoTools source.

## Transitive dependencies

The dataset geometry executable additionally links Google S2 Geometry 0.10.0
(Copyright Google Inc., Apache-2.0), Abseil 20210324.2 (Copyright Google Inc.
and The Abseil Authors, Apache-2.0), and system OpenSSL 3 (Apache-2.0).
S2's original LICENSE and NOTICE are retained under
`third_party/src/s2geometry-0.10.0/`; Abseil's notices are retained under
`third_party/local/usr/share/doc/libabsl-dev/copyright`. S2 has one compatibility
change replacing HashOf with Hash<pair>, recorded in scripts/build_local_s2.sh.
Archive versions and checksums are recorded in scripts/build_local_s2.sh.

libsodium uses the ISC license; Boost uses Boost Software License 1.0. coproto,
macoro, function2, libdivide and other dependencies retain their own source and
installed license notices. These dependencies are linked from the existing
installation, not copied into this project. When distributing a combined binary,
include the exact dependency license texts from that installation as well.
