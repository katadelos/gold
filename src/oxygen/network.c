#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "core/json.h"
#include "core/process.h"
#include "core/storage.h"
#include "gold.h"
#include "oxygen/network.h"
#include "oxygen/pairing.h"
#include "platform/device.h"
#include "platform/runtime.h"

#define SDK_RUN SDK "/control/run"

struct dhcp_lease {
    char interface[16];
    char local[INET_ADDRSTRLEN];
    char host[INET_ADDRSTRLEN];
    char netmask[INET_ADDRSTRLEN];
    char owner[128];
};

static int ssh_running(void) {
    char *arguments[] = {"/bin/sh", SDK_RUN, "supernet", "status-json", NULL};
    char bytes[8192];

    if (run_program(arguments, sizeof(bytes), bytes)) {
        return -1;
    }

    cJSON *status = parse_json_object(bytes);
    const cJSON *ssh = cJSON_GetObjectItemCaseSensitive(status, "ssh");
    const cJSON *usb = cJSON_GetObjectItemCaseSensitive(status, "usbEnabled");
    const char *address = json_string(status, "address");
    bool valid = json_number(status, "schema") == 1 && cJSON_IsBool(ssh) &&
                 address && !strcmp(address, "192.168.15.244") &&
                 json_number(status, "port") == 22 &&
                 json_number(status, "prefix") == 24 &&
                 (!cJSON_IsTrue(ssh) || cJSON_IsTrue(usb));
    int running = valid ? cJSON_IsTrue(ssh) : -1;

    cJSON_Delete(status);
    return running;
}

static bool compatible_lease(const struct dhcp_lease *lease) {
    struct in_addr host;

    if (strcmp(lease->interface, "usb0") ||
        strcmp(lease->local, "192.168.15.244") ||
        strcmp(lease->netmask, "255.255.255.0")) {
        return false;
    }
    if (inet_pton(AF_INET, lease->host, &host) != 1) {
        return false;
    }

    const unsigned char *ip = (const unsigned char *)&host.s_addr;
    return ip[0] == 192 && ip[1] == 168 && ip[2] == 15 && ip[3] != 0 &&
           ip[3] != 244 && ip[3] != 255;
}

static int save_usb(const struct usb_connection *usb) {
    cJSON *record = cJSON_CreateObject();

    if (!record) {
        return -1;
    }
    cJSON_AddStringToObject(record, "boot", usb->boot);
    cJSON_AddStringToObject(record, "owner", usb->owner);
    cJSON_AddBoolToObject(record, "startedSsh", usb->started_ssh);
    cJSON_AddBoolToObject(record, "ownsDhcp", usb->owns_dhcp);
    cJSON_AddBoolToObject(record, "reserved", usb->reserved);
    int status = write_record(GOLD "/usb.json", record, 0600);

    cJSON_Delete(record);
    return status;
}

static int acquire_dhcp(struct usb_connection *usb) {
    char state[512];
    char *query[] = {"/bin/sh", SDK_RUN, "usbnet-autoip", "status", NULL};
    char *start[] = {"/bin/sh",
                     SDK_RUN,
                     "usbnet-autoip",
                     "start",
                     "usb0",
                     "192.168.15.244",
                     "192.168.15.1",
                     "255.255.255.0",
                     usb->owner,
                     NULL};

    if (run_program(query, sizeof(state), state)) {
        return -1;
    }
    state[strcspn(state, "\r\n")] = 0;
    if (!strcmp(state, "Stopped")) {
        usb->owns_dhcp = true;
        if (save_usb(usb)) {
            return -1;
        }
        return run_program(start, 0, NULL);
    }
    struct dhcp_lease lease;
    char extra;
    int fields = sscanf(state,
                        "%15s %15s %15s %15s %127s %c",
                        lease.interface,
                        lease.local,
                        lease.host,
                        lease.netmask,
                        lease.owner,
                        &extra);

    if (fields != 5 || !compatible_lease(&lease)) {
        return -1;
    }
    usb->owns_dhcp = !strcmp(lease.owner, usb->owner);
    return save_usb(usb);
}

int release_usb(struct usb_connection *usb) {
    char *stop_dhcp[] =
        {"/bin/sh", SDK_RUN, "usbnet-autoip", "stop", usb->owner, NULL};
    char *stop_ssh[] = {"/dev/supernet-sdk/bin/supernet", "stop", NULL};
    char boot[64];

    if (read_boot_id(boot)) {
        return -1;
    }
    if (strcmp(boot, usb->boot)) {
        usb->reserved |= usb->started_ssh;
        usb->started_ssh = false;
        usb->owns_dhcp = false;
    }
    if (usb->owns_dhcp) {
        usb->owns_dhcp = run_program(stop_dhcp, 0, NULL) != 0;
    }
    if (usb->started_ssh) {
        int running = ssh_running();

        usb->started_ssh =
            running < 0 || (running && run_program(stop_ssh, 0, NULL));
    }
    if (usb->reserved) {
        usb->reserved = set_usb_mode(0) != 0;
    }
    if (usb->owns_dhcp || usb->started_ssh || usb->reserved) {
        save_usb(usb);
        return -1;
    }
    return remove_file(GOLD "/usb.json");
}

int reserve_usb(struct usb_connection *usb) {
    int mode;

    *usb = (struct usb_connection){0};

    if (read_boot_id(usb->boot) ||
        get_property("com.lab126.volumd", "useUsbForNetwork", &mode)) {
        return -1;
    }
    if (mode != 0 && mode != 1) {
        return -1;
    }
    usb->reserved = mode == 0;
    if (save_usb(usb)) {
        return -1;
    }
    if (mode == 0 || access("/sys/class/net/usb0", F_OK)) {
        return set_usb_mode(1);
    }
    return 0;
}

int recover_usb(void) {
    const struct device device = {.root = "/"};
    struct usb_connection usb = {0};
    cJSON *record;
    int found = read_record(&device, GOLD "/usb.json", &record);

    if (found <= 0) {
        return found;
    }
    int invalid =
        json_read_string(record, "boot", sizeof(usb.boot), usb.boot) ||
        json_read_string(record, "owner", sizeof(usb.owner), usb.owner) ||
        json_read_bool(record, "reserved", &usb.reserved) ||
        json_read_bool(record, "startedSsh", &usb.started_ssh) ||
        json_read_bool(record, "ownsDhcp", &usb.owns_dhcp);

    cJSON_Delete(record);
    if (invalid) {
        return -1;
    }
    const char *owner = usb.owner;
    static const char prefix[] = "oxygen-";

    if ((usb.owns_dhcp && !*owner) ||
        (*owner && (strncmp(owner, prefix, sizeof(prefix) - 1) ||
                    !valid_pairing_session(owner + sizeof(prefix) - 1)))) {
        return -1;
    }
    return release_usb(&usb);
}

const char *acquire_usb(const struct pairing *pairing,
                        bool installing,
                        struct usb_connection *usb) {
    char *start_ssh[] = {"/bin/sh",
                         SDK_RUN,
                         "supernet",
                         "start-usb-guarded",
                         NULL};
    char *authorize[] = {"/bin/sh",
                         SDK_RUN,
                         "supernet",
                         "authorize-key",
                         (char *)pairing->public_key,
                         NULL};
    int running = ssh_running();

    if (running < 0) {
        return "Supernet needs its default USB address and port";
    }
    if (!*usb->boot && reserve_usb(usb)) {
        return "Cannot prepare the USB connection";
    }
    snprintf(usb->owner, sizeof(usb->owner), "oxygen-%s", pairing->session);
    if (running) {
        if (run_program(authorize, 0, NULL)) {
            return "Could not refresh the Oxygen pairing key";
        }
    } else {
        usb->started_ssh = true;
        if (save_usb(usb)) {
            return "Cannot record Supernet ownership";
        }
        if (installing && display_status("Setting up your Kindle",
                                         "Getting ready to connect to Oxygen.",
                                         DISPLAY_CONNECT)) {
            return "Cannot display connection progress";
        }
        if (run_program(start_ssh, 0, NULL)) {
            return "Could not start Supernet";
        }
        usb->reserved = false;
        if (save_usb(usb)) {
            return "Cannot record USB handoff";
        }
    }
    if (acquire_dhcp(usb)) {
        return "Could not acquire USB DHCP";
    }
    if (publish_pairing(pairing)) {
        return "Could not publish the Oxygen storage pairing";
    }
    return NULL;
}
