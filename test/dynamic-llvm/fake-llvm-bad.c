void LLVMGetVersion(unsigned* major, unsigned* minor, unsigned* patch) {
	if (major) *major = 99997;
	if (minor) *minor = 0;
	if (patch) *patch = 0;
}
