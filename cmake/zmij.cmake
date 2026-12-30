# zmij writes the shortest text of a double at compile time, for a schema
# DEFAULT (#1094). Only its header is used, from constant evaluation, so nothing
# of zmij is built or linked.
cpmaddpackage(
  NAME
  zmij
  GITHUB_REPOSITORY
  vitaut/zmij
  GIT_TAG
  v1.2
  GIT_SHALLOW
  FALSE
  DOWNLOAD_ONLY
  YES)

target_include_directories(${PROJECT_NAME} SYSTEM PUBLIC "${zmij_SOURCE_DIR}")
