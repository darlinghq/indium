void LLVMGetVersion(unsigned* major, unsigned* minor, unsigned* patch) {
	if (major) *major = 99998;
	if (minor) *minor = 1;
	if (patch) *patch = 3;
}
