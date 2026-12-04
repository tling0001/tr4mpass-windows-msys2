# Windows UCRT64 device inventory

This is a small, standalone Windows diagnostic utility. It uses the Windows
Plug and Play (SetupAPI) database to list present devices whose metadata
identifies them as Apple devices.

It is deliberately independent of the tr4mpass application and its bypass
modules. It does **not**:

- communicate with a connected device or claim to verify its state;
- open USB interfaces or issue USB control/bulk transfers;
- enter or interact with DFU mode;
- exploit device vulnerabilities, alter activation state, or modify a device.

## Build with MSYS2 UCRT64

Open the **MSYS2 UCRT64** terminal. Install GCC and Make if needed:

    pacman -S --needed make mingw-w64-ucrt-x86_64-gcc

From the repository root, build the diagnostic utility:

    make -C windows/ucrt64-diagnostics

Run it:

    ./windows/ucrt64-diagnostics/device_inventory.exe

Clean the generated executable:

    make -C windows/ucrt64-diagnostics clean

The build uses the Windows SetupAPI library (linker flag `-lsetupapi`).
It does not require the main application's third-party libraries.

The result depends on the Windows USB driver and Plug and Play metadata. A
missing entry is not proof that the cable, device, or USB connection is faulty.

## Scope

This is a native Windows build check for a safe, read-only inventory tool.
It is **not** a Windows port of the main tr4mpass program, and it does not
make the existing application or its device workflows Windows-compatible.
