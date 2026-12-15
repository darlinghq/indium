#include <stddef.h>
#include <string.h>
static void dummyFn(void) {}
void* vkGetInstanceProcAddr(void* instance, const char* name) {
	(void)instance;
	if (!name) return NULL;
	if (strcmp(name, "vkCreateInstance") == 0 ||
	    strcmp(name, "vkEnumerateInstanceLayerProperties") == 0 ||
	    strcmp(name, "vkEnumerateInstanceExtensionProperties") == 0) {
		return (void*)dummyFn;
	}
	return NULL;
}
