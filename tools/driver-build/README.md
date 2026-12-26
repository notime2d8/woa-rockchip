# Building the drivers on Linux

`build.py` compiles the Windows drivers of the RG Vita Pro and the Indiedroid
Nova with Microsoft's ARM64 compiler under Wine, checks each INF, writes the
catalog and test-signs both.

```sh
sudo apt install wine osslsigncode git gcc make openssl curl patch llvm-22
python3 tools/driver-build/fetch_toolchain.py ../vita-toolchain
python3 tools/driver-build/build.py vita          # or nova; or some names: vita dwcmshc
```

The first script runs once. It asks you to accept Microsoft's licences, then
downloads the compiler, headers and libraries from Microsoft (735 MB) and makes
your own test certificates. Wine has to be version 10 or newer; `llvm-22` comes
from [apt.llvm.org](https://apt.llvm.org).

- Packages go to `../work/<board>/drivers`; `--list` shows where, `--out DIR`
  writes them somewhere else.
- Bluetooth needs `drivers/bluetooth/rtkh5bt/firmware/fetch.sh` first.
- The Nova's USB-C driver needs
  [edk2-rk3588](https://github.com/notime2d8/edk2-rk3588) next to this folder.

With Visual Studio and the WDK the projects build as usual instead.
