# Run in OpenAL Soft 1.25.2's sources once they're unpacked: Visual Studio 2026's library no longer lets
# std::unique_ptr's operator* be named as a member function pointer. The same, as a lambda.
set(file "alc/alc.cpp")
file(READ "${file}" text)
string(REPLACE "std::views::transform(&ContextBase::EffectSlotCluster::operator*)"
	"std::views::transform([](ContextBase::EffectSlotCluster const &cluster) -> auto& { return *cluster; })"
	text "${text}")
file(WRITE "${file}" "${text}")
