# Pinned by commit SHA, not tag: upstream deleted the 24.08.1 tag, so a cold CPM
# cache could no longer fetch it. Renovate follows upstream main
# (renovate.json). GIT_SHALLOW FALSE: CPM already full-clones a hash pin; it is
# spelled out only to keep the #709 policy (every pin) uniform.
cpmaddpackage(
  NAME
  cmake-scripts
  GITHUB_REPOSITORY
  StableCoder/cmake-scripts
  GIT_TAG
  c012a75c255e57523c9e2faacd86356439318542
  GIT_SHALLOW
  FALSE)
