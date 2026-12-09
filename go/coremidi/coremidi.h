#include <CoreMIDI/CoreMIDI.h>
#include <stdint.h>

OSStatus mpInit(void);
void mpRunLoop(void);
char *mpName(MIDIEndpointRef e); // malloc'd, NULL if none
int mpOffline(MIDIEndpointRef e);
OSStatus mpConnect(MIDIEndpointRef src, uintptr_t id);
OSStatus mpDisconnect(MIDIEndpointRef src);
OSStatus mpSend(MIDIEndpointRef dst, const unsigned char *data, int n);
OSStatus mpVirtualSource(const char *name, MIDIEndpointRef *out);
OSStatus mpVirtualDestination(const char *name, uintptr_t id, MIDIEndpointRef *out);
OSStatus mpReceived(MIDIEndpointRef src, const unsigned char *data, int n);
OSStatus mpDispose(MIDIEndpointRef e);
