#include "coremidi.h"
#include "_cgo_export.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static MIDIClientRef client;
static MIDIPortRef inPort, outPort;

// Input from a connected source: the connection refCon is the Go handler id.
static void portRead(const MIDIPacketList *pl, void *portRef, void *connRef)
{
    const MIDIPacket *p = &pl->packet[0];
    for (UInt32 i = 0; i < pl->numPackets; i++) {
        goMIDIInput((uintptr_t)connRef, (unsigned char *)p->data, p->length);
        p = MIDIPacketNext(p);
    }
}

// Input to one of our virtual destinations: the endpoint refCon is the handler id.
static void destRead(const MIDIPacketList *pl, void *destRef, void *connRef)
{
    const MIDIPacket *p = &pl->packet[0];
    for (UInt32 i = 0; i < pl->numPackets; i++) {
        goMIDIInput((uintptr_t)destRef, (unsigned char *)p->data, p->length);
        p = MIDIPacketNext(p);
    }
}

OSStatus mpInit(void)
{
    OSStatus s = MIDIClientCreate(CFSTR("magicplug"), NULL, NULL, &client);
    if (s) return s;
    if ((s = MIDIInputPortCreate(client, CFSTR("in"), portRead, NULL, &inPort))) return s;
    return MIDIOutputPortCreate(client, CFSTR("out"), &outPort);
}

// CoreMIDI updates its device list through the run loop of the thread that created the client.
void mpRunLoop(void)
{
    for (;;)
        if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, false) == kCFRunLoopRunFinished) usleep(100000);
}

char *mpName(MIDIEndpointRef e)
{
    CFStringRef s = NULL;
    if (MIDIObjectGetStringProperty(e, kMIDIPropertyDisplayName, &s) || !s) return NULL;
    char buf[256];
    Boolean ok = CFStringGetCString(s, buf, sizeof buf, kCFStringEncodingUTF8);
    CFRelease(s);
    return ok ? strdup(buf) : NULL;
}

int mpOffline(MIDIEndpointRef e)
{
    SInt32 v = 0;
    MIDIObjectGetIntegerProperty(e, kMIDIPropertyOffline, &v);
    return v != 0;
}

OSStatus mpConnect(MIDIEndpointRef src, uintptr_t id) { return MIDIPortConnectSource(inPort, src, (void *)id); }
OSStatus mpDisconnect(MIDIEndpointRef src) { return MIDIPortDisconnectSource(inPort, src); }

static MIDIPacketList *packets(const unsigned char *data, int n, size_t *size)
{
    *size = (size_t)n + 256;
    MIDIPacketList *pl = malloc(*size);
    MIDIPacket *p = MIDIPacketListInit(pl);
    if (!MIDIPacketListAdd(pl, *size, p, 0, (ByteCount)n, data)) { free(pl); return NULL; }
    return pl;
}

OSStatus mpSend(MIDIEndpointRef dst, const unsigned char *data, int n)
{
    size_t size;
    MIDIPacketList *pl = packets(data, n, &size);
    if (!pl) return -1;
    OSStatus s = MIDISend(outPort, dst, pl);
    free(pl);
    return s;
}

OSStatus mpReceived(MIDIEndpointRef src, const unsigned char *data, int n)
{
    size_t size;
    MIDIPacketList *pl = packets(data, n, &size);
    if (!pl) return -1;
    OSStatus s = MIDIReceived(src, pl);
    free(pl);
    return s;
}

static CFStringRef cfstr(const char *s) { return CFStringCreateWithCString(NULL, s, kCFStringEncodingUTF8); }

OSStatus mpVirtualSource(const char *name, MIDIEndpointRef *out)
{
    CFStringRef n = cfstr(name);
    OSStatus s = MIDISourceCreate(client, n, out);
    CFRelease(n);
    return s;
}

OSStatus mpVirtualDestination(const char *name, uintptr_t id, MIDIEndpointRef *out)
{
    CFStringRef n = cfstr(name);
    OSStatus s = MIDIDestinationCreate(client, n, destRead, (void *)id, out);
    CFRelease(n);
    return s;
}

OSStatus mpDispose(MIDIEndpointRef e) { return MIDIEndpointDispose(e); }
