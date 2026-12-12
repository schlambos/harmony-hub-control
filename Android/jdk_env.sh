#!/usr/bin/env bash
# Picks the JDK Melodious's Android build runs on, and prints its JAVA_HOME.
#
# The Kotlin compiler this project pins works on Java 17 and Java 21 only, so
# a candidate is accepted on the version its `java -version` reports, never on
# the path alone: a Homebrew `openjdk@21` prefix can hold a newer runtime (a
# Java 25 has been seen there), and that breaks the build.
#
# Search order:
#   1. JAVA_HOME, when it is already set to a Java 17 or 21
#   2. /usr/libexec/java_home -v 17, then -v 21 (macOS)
#   3. Homebrew's openjdk@17, then openjdk@21
#   4. Android Studio's bundled JBR
#
# Overrides, mostly for tests and unusual installs:
#   MELODIOUS_JDK_CANDIDATES  colon-separated java homes to search *instead*
#                             of the list above (JAVA_HOME is still tried first)
#   JAVA_HOME_CMD             the java_home tool to ask (default
#                             /usr/libexec/java_home)
#   HOMEBREW_PREFIX           search this Homebrew prefix and no other
#
# Prints the chosen home on stdout and exits 0, or prints nothing on stdout,
# says why on stderr and exits 1.

set -u

# The major version a java home reports, or nothing when it has no usable java.
jdk_major() {
  local home="$1" line major
  [ -x "$home/bin/java" ] || return 1
  line="$("$home/bin/java" -version 2>&1 | head -n 1)" || return 1
  # openjdk version "17.0.21.1" 2026-11-17 / java version "1.8.0_401"
  major="$(printf '%s\n' "$line" | sed -n 's/.*version "\([0-9][0-9]*\).*/\1/p' | head -n 1)"
  [ -n "$major" ] || return 1
  printf '%s\n' "$major"
}

# 17 and 21 only.
jdk_usable() {
  local major
  major="$(jdk_major "$1")" || return 1
  [ "$major" = "17" ] || [ "$major" = "21" ]
}

candidates=()

if [ -n "${MELODIOUS_JDK_CANDIDATES:-}" ]; then
  # An explicit list replaces the built-in search.
  OLD_IFS="$IFS"
  IFS=':'
  for home in $MELODIOUS_JDK_CANDIDATES; do
    [ -n "$home" ] && candidates+=("$home")
  done
  IFS="$OLD_IFS"
else
  [ -n "${JAVA_HOME:-}" ] && candidates+=("$JAVA_HOME")

  JAVA_HOME_CMD="${JAVA_HOME_CMD:-/usr/libexec/java_home}"
  if [ -x "$JAVA_HOME_CMD" ]; then
    for want in 17 21; do
      home="$("$JAVA_HOME_CMD" -v "$want" 2>/dev/null || true)"
      [ -n "$home" ] && candidates+=("$home")
    done
  fi

  if [ -n "${HOMEBREW_PREFIX:-}" ]; then
    prefixes=("$HOMEBREW_PREFIX")
  else
    prefixes=(/opt/homebrew /usr/local)
  fi
  for prefix in ${prefixes[@]+"${prefixes[@]}"}; do
    for formula in openjdk@17 openjdk@21; do
      candidates+=("$prefix/opt/$formula/libexec/openjdk.jdk/Contents/Home")
    done
  done

  candidates+=(
    "/Applications/Android Studio.app/Contents/jbr/Contents/Home"
    "${HOME:-/nonexistent}/Applications/Android Studio.app/Contents/jbr/Contents/Home"
  )
fi

for home in ${candidates[@]+"${candidates[@]}"}; do
  if jdk_usable "$home"; then
    printf '%s\n' "$home"
    exit 0
  fi
done

{
  echo "ERROR: no Java 17 or Java 21 was found, and the Android build needs one."
  echo "Tried:"
  for home in ${candidates[@]+"${candidates[@]}"}; do
    if [ -x "$home/bin/java" ]; then
      echo "  $home (Java $(jdk_major "$home" || echo "unknown"))"
    else
      echo "  $home (no java there)"
    fi
  done
  echo "Fix it with one of:"
  echo "  brew install openjdk@17"
  echo "  export JAVA_HOME=\$(/usr/libexec/java_home -v 17)"
  echo "  install Android Studio (its bundled JBR is used as a last resort)"
} >&2
exit 1
