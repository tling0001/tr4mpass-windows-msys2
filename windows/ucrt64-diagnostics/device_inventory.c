/*
 * Native Windows USB device inventory for MSYS2 UCRT64.
 *
 * This utility uses Windows Plug and Play metadata only. It does not open
 * USB interfaces, communicate with Apple devices, enter DFU, or modify them.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>

#include <stdio.h>
#include <string.h>

static int contains_apple_marker(const char *description, const char *hardware_ids)
{
    return (description && strstr(description, "Apple") != NULL) ||
           (hardware_ids && strstr(hardware_ids, "VID_05AC") != NULL);
}

static void print_property(HDEVINFO devices, SP_DEVINFO_DATA *device,
                           DWORD property, const char *label)
{
    char buffer[4096] = {0};
    DWORD type = 0;
    DWORD required = 0;

    if (!SetupDiGetDeviceRegistryPropertyA(
            devices, device, property, &type, (PBYTE)buffer,
            (DWORD)sizeof(buffer), &required)) {
        return;
    }

    printf("    %s: ", label);
    if (type == REG_MULTI_SZ) {
        const char *item = buffer;
        int first = 1;
        while (*item) {
            if (!first) {
                printf("; ");
            }
            printf("%s", item);
            item += strlen(item) + 1;
            first = 0;
        }
        printf("\n");
    } else if (type == REG_SZ || type == REG_EXPAND_SZ) {
        printf("%s\n", buffer);
    }
}

int main(void)
{
    HDEVINFO devices = SetupDiGetClassDevsA(
        NULL, NULL, NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    SP_DEVINFO_DATA device;
    DWORD index;
    DWORD enumeration_error = ERROR_SUCCESS;
    unsigned int matches = 0;

    if (devices == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "Could not enumerate Windows Plug and Play devices (error %lu).\n",
                (unsigned long)GetLastError());
        return 1;
    }

    printf("Apple USB device inventory (Windows Plug and Play)\n");
    printf("Read-only inventory; no device communication or changes are performed.\n\n");

    for (index = 0; ; ++index) {
        char description[1024] = {0};
        char hardware_ids[4096] = {0};
        DWORD type = 0;
        DWORD required = 0;

        device.cbSize = sizeof(device);
        if (!SetupDiEnumDeviceInfo(devices, index, &device)) {
            /* Capture this immediately; later API calls may overwrite LastError. */
            enumeration_error = GetLastError();
            break;
        }

        SetupDiGetDeviceRegistryPropertyA(
            devices, &device, SPDRP_FRIENDLYNAME, &type,
            (PBYTE)description, (DWORD)sizeof(description), &required);

        if (description[0] == '\0') {
            SetupDiGetDeviceRegistryPropertyA(
                devices, &device, SPDRP_DEVICEDESC, &type,
                (PBYTE)description, (DWORD)sizeof(description), &required);
        }

        SetupDiGetDeviceRegistryPropertyA(
            devices, &device, SPDRP_HARDWAREID, &type,
            (PBYTE)hardware_ids, (DWORD)sizeof(hardware_ids), &required);

        if (!contains_apple_marker(description, hardware_ids)) {
            continue;
        }

        printf("[%u] %s\n", ++matches,
               description[0] ? description : "(unnamed device)");
        print_property(devices, &device, SPDRP_MFG, "Manufacturer");
        print_property(devices, &device, SPDRP_HARDWAREID, "Hardware IDs");
        print_property(devices, &device, SPDRP_CLASS, "Device class");
        printf("\n");
    }

    SetupDiDestroyDeviceInfoList(devices);

    if (enumeration_error != ERROR_NO_MORE_ITEMS) {
        fprintf(stderr, "Enumeration ended with Windows error %lu.\n",
                (unsigned long)enumeration_error);
        return 1;
    }

    if (matches == 0) {
        printf("No present Apple USB devices were identified by their PnP metadata.\n");
        printf("Try a known data-capable cable and a different USB port.\n");
    } else {
        printf("Found %u matching device(s).\n", matches);
    }

    return 0;
}
