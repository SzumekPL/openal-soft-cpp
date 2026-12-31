# Runs in the fetched OpenAL Soft sources. MSVC 19.52 cannot take the address of unique_ptr::operator* any more.
# Fixed upstream after 1.25.2; without the old text this does nothing, so it can go with the next release.
file(READ alc/alc.cpp source)
string(REPLACE "std::views::transform(&ContextBase::EffectSlotCluster::operator*)"
    "std::views::transform([](ContextBase::EffectSlotCluster const &cluster) -> auto& { return *cluster; })"
    source "${source}")
file(WRITE alc/alc.cpp "${source}")
