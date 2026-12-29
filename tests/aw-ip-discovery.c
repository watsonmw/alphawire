// Exercise the private SSDP description reader with in-memory HTTP responses.
#include <assert.h>
#include <stdio.h>
#include "aw/aw-util.h"
#include "aw/platform/ip/http-client.h"

static const char* servicePath;
static const char* expectedUrl;
static const char* ssh;
static const char* pairing;
static const char* udn = "";
static const char* deviceInfo = "";
static int requests;

static b32 GetFixture(MAllocator* allocator, MStrView url, HttpResponse* response) {
    static char description[1024], service[512];
    *response = (HttpResponse){.statusCode=200};
    if (++requests == 1) {
        snprintf(description, sizeof(description),
            "<root><device><friendlyName>Camera</friendlyName><manufacturer>Sony</manufacturer>"
            "%s"
            "<serviceList><service><serviceType>Other</serviceType><SCPDURL>/wrong</SCPDURL></service>"
            "<service><SCPDURL>%s</SCPDURL>"
            "<serviceType>urn:schemas-sony-com:service:DigitalImaging:1</serviceType>"
            "</service></serviceList></device></root>", udn, servicePath);
        response->body = MStrViewFromCStr(description);
    } else {
        assert(requests == 2 && MStrViewEqIgnoreCaseC(url, expectedUrl));
        snprintf(service, sizeof(service),
            "<scpd><unrelated><X_SSH_Support>Enable</X_SSH_Support></unrelated>%s"
            "<X_ConnectionInfo><X_SSH_Support> %s </X_SSH_Support></X_ConnectionInfo>"
            "<X_PTP_Information><X_PTP_PairingNecessity>%s</X_PTP_PairingNecessity>"
            "</X_PTP_Information></scpd>", deviceInfo, ssh, pairing);
        response->body = MStrViewFromCStr(service);
    }
    return TRUE;
}

#define Http_Get GetFixture
#include "aw/platform/ip/aw-backend-ip.c"
#undef Http_Get

static void Check(const char* path, const char* url, const char* support, const char* pair,
                  b32 expectSsh, b32 expectPairing, const char* expectedSerial, const char* expectedMac) {
    servicePath = path;
    expectedUrl = url;
    ssh = support;
    pairing = pair;
    requests = 0;
    MAllocator allocator = {0};
    Aw_InitDefaultAllocator(&allocator);
    AwPtpIpBackend backend = {.allocator=&allocator};
    AwDeviceList list = {.allocator=&allocator};
    MStrView location = MStrViewFromCStr("http://camera:64321/desc/dd.xml");
    assert(AddDeviceFromDiscoveryUrl(&backend, &list.devices, location));
    assert(!AddDeviceFromDiscoveryUrl(&backend, &list.devices, location));
    assert(requests == 2 && list.devices.size == 1);
    assert(list.devices.data[0].sshRequired == expectSsh);
    assert(list.devices.data[0].pairingRequired == expectPairing);
    MStrView serial = MStrViewFromStr(list.devices.data[0].serial);
    MStrView expected = MStrViewFromCStr(expectedSerial);
    assert(MStrViewEq(&serial, &expected));
    MStrView mac = MStrViewFromStr(list.devices.data[0].macAddress);
    expected = MStrViewFromCStr(expectedMac);
    assert(MStrViewEq(&mac, &expected));
    AwDeviceList_Close(&list);
}

int main(void) {
    udn = "<UDN> uuid:00000000-0005-0010-8000-012345abcdef </UDN>";
    deviceInfo = "<X_DigitalImagingDeviceInfo><X_DeviceInfo>"
                 "<X_MacAddress> AA:BB:CC:DD:EE:FF </X_MacAddress></X_DeviceInfo></X_DigitalImagingDeviceInfo>";
    Check("/service", "http://camera:64321/service", "", "", FALSE, FALSE, "", "AA:BB:CC:DD:EE:FF");
    deviceInfo = "<X_DigitalImagingDeviceInfo><X_DeviceInfo>"
                 "<X_MacAddress>   </X_MacAddress></X_DeviceInfo></X_DigitalImagingDeviceInfo>";
    Check("/service", "http://camera:64321/service", "", "", FALSE, FALSE, "", "012345abcdef");
    deviceInfo = "<X_DeviceInfo><X_SerialVersion> 00123456 </X_SerialVersion></X_DeviceInfo>";
    Check("/camera.xml", "http://camera:64321/camera.xml", "Enable", "Necessary", TRUE, FALSE, "00123456", "012345abcdef");
    deviceInfo = "";
    Check("/service", "http://camera:64321/service", "", "Enable", FALSE, TRUE, "", "012345abcdef");
    udn = "<UDN>uuid:short</UDN>";
    deviceInfo = "<X_DeviceInfo><X_SerialVersion>98765432</X_SerialVersion></X_DeviceInfo>";
    Check("camera.xml", "http://camera:64321/desc/camera.xml", "Disable", "Necessary", FALSE, TRUE, "98765432", "");
    udn = "";
    deviceInfo = "";
    Check("http://camera:8123/s", "http://camera:8123/s", "Disable", "Unnecessary", FALSE, FALSE, "", "");
    return 0;
}
