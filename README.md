![maintained](http://img.shields.io/badge/status-maintained-brightgreen.png)
[![CI](https://github.com/eladraz/dismount/actions/workflows/ci.yml/badge.svg?branch=master)](https://github.com/eladraz/dismount/actions/workflows/ci.yml)
[![coverity status](https://scan.coverity.com/projects/11707/badge.svg)](https://scan.coverity.com/projects/eladraz-dismount)

dismount
========
Dismonut is a cross-compile, cross-platform C++ library that implements generic assembler and disassembler.
The library includes an easy abstraction layer for OS-dependent code.

Requirements
============
Windows
-------
Need [Visual Studio](http://www.visualstudio.com/en-us/products/visual-studio-express-vs.aspx) Express 2010 or higher, or Visual Studio 2010 or higher.

Ubuntu (Debian)
---------------
`sudo apt-get install automake autoconf libtool build-essential git-core`

CentOS/Fedora/Redhat
--------------------
* Building tools
    `sudo yum install autoconf automake gcc-c++`
    `sudo dnf install autoconf automake gcc-c++`
> ***Some distributions of CentOS have a problem with libstd++ (need to check). For some reason the symbol __cxa_get_exception_ptr is not defined.***

ArchLinux
---------
* Building tools
    `sudo pacman -S base-devel automake autoconf git`
    `sudo pacman -S gcc-multilib libtool-multilib binutils-multilib`

Cygwin
------
Install [cygwin](http://www.cygwin.com/) with the following packages:
* gcc
* g++
* automake
* autoconf
* libtool

Setting Up Environment
======================
Git
---
```
git clone https://github.com/eladraz/xStl
git clone https://github.com/eladraz/dismount
```

Set up the following environment variables:
>
```
export XSTL_PATH=`pwd`/xStl
export DISMOUNT_PATH=`pwd`/dismount
```

> In order to test flow-Mapper you should also include
> ```
> export PELIB_PATH=`pwd`/pe
> ```

Windows
-------
In order to pass variable arguments to [Visual Studio](http://www.visualstudio.com/en-us/products/visual-studio-express-vs.aspx), you need to declare the following system arguments:
* XSTL_PATH     (for example: `C:\WORK\github\xStl`)
* DISMOUNT_PATH (for example: `C:\WORK\github\dismount`)
* PELIB_PATH    (optional)

> To add system variables you should:
>> * Right-click **My Computer**, and then click **Properties**.
>> * Click the **Advanced** tab.
>> * Click **Environment variables**.
>> * Click *New* to add a new variable name (e.g. `DISMOUNT_PATH`) and its location (e.g. `C:\WORK\github\dismount`).

How to Build
============
CMake
-----
CMake is cross-compile system for many platform and many system.
You can read about it more [here](https://cmake.org/install/)

Here is a quick example on how to run xStl with ninja build:
```
mkdir build
cd build
cmake -G Ninja ..
ninja -j
```

Windows
-------
In order to build the dismount library, open `dismount.sln` solution project with [Visual Studio](http://www.visualstudio.com/en-us/products/visual-studio-express-vs.aspx).
In Visual Studio's configuration manager, choose the desired build configuration (Win32/x64/Debug/Release) and build `dismount`.

Linux
-----
### Compilation Shortcut (build.sh script)

Build all projects (the default configuration of the compilation script is the debug/unicode version):
>
```
cd dismount
./build.sh
cd ../
```

In order to compile dismount you can simply run `build.sh`:
```
#/bin/sh
PWD=`pwd`
./autogen.sh && ./configure [--prefix=${PWD}/out] [--enable-debug] [--enable-unicode] [--enable-tests] && make -j4 && make install
```

### Compile
1. Run `./autogen.sh` in order to generate `Makefile` configure script.
2. Run `./configure` to generate `Makefile` (see **Configure Argument** section, below).
3. Run `make` and `make install`.

#### Configure Argument
* --enable-debug      Compile with debugging flags
* --enable-unicode    Compile with UNICODE support
* --enable-tests      Compile dismount unit-tests

### Cross-Compile
In order to cross-compile (ARM, for example):
```
./autogen.sh
./configure --build= --host=arm-none-linux-gnueabi
```
Please note that it is important to have a PATH to the cross-compiler bin folder (e.g. `arm-none-linux-gnueabi-g++`).

Code generation
===============
The semantic lowering turns a lifted and legalized block into native code. Two
targets exist, `AMD64Lowering` (x86-64) and `A64Lowering` (AArch64, little endian).
Both keep the guest registers and the temporaries in a state area addressed by one
register, read and write the guest memory through a base register, and leave the
block through labels (a fall through or a jump to a block label), or by a branch,
call, return or trap that hands the guest address back to the caller. The targets
share `SemanticLoweredBlock`, the labels (`SemanticLabel`) and the driver base
(`BlockLoweringBase`).

The A64 target declares which instructions it lowers (`isSupported`) and the
legalizer rewrites the others (for example the guest memory model: a total store
order guest gets fences on this weakly ordered target). A feature set selects the
atomic forms (load/store exclusive, or the large system extension). The words of
the instructions come from the typed emitter `a64::A64Emitter`; its encodings are
checked against `llvm-mc` (see below).

Running the generated code needs executable memory (`cVirtualMemory::reserveCode`):
on AArch64 Linux and macOS (Apple silicon) the lowered code runs natively; on every
other host the same code is lifted back and interpreted. Under the macOS hardened
runtime the program needs the `com.apple.security.cs.allow-jit` entitlement
(`tests/arm/tools/allow-jit.plist`); without it the native runs report a skip.

Tests:
* `test_dismount` runs the lowering suites for every host. The `a64 native` lines
  count the rows run on the host CPU, the `a64 lift-back` lines the rows run through
  the A64 lifter and the interpreter. Both are compared with the interpreter on the
  unlegalized block.
* `tests/arm/tools/a64_golden.py --llvm-mc <path> --strict` compares the emitter
  words with `llvm-mc`.
* A hash of the x86-64 output of each lowering suite is pinned, so a change of the
  shared code that alters x86-64 code is noticed.

License
=======
Please see LICENSE file
