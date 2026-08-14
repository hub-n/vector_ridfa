# Sets up a user-local Temurin JDK 21 installation.

export JAVA_HOME="${JAVA_HOME:-$HOME/.local/jdk/current}"
export PATH="$JAVA_HOME/bin:$PATH"

if ! command -v java >/dev/null 2>&1; then
  echo "Java not found. Install JDK 21 to ~/.local/jdk/current" >&2
  return 1 2>/dev/null || exit 1
fi

java_version="$(java -version 2>&1 | head -n1)"
echo "Using Java: $java_version"
echo "JAVA_HOME=$JAVA_HOME"
