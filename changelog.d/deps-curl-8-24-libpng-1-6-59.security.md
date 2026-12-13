- **The bundled HTTPS fetch library is updated to curl 8.24.0 and the bundled
  libpng to 1.6.59.** curl 8.24.0 includes the fixes for the 38
  vulnerabilities published with curl 8.23.0 and 8.24.0 (CVE-2026-86410,
  CVE-2026-86412, CVE-2026-86413, CVE-2026-86414, CVE-2026-86415,
  CVE-2026-87861, CVE-2026-87862, CVE-2026-87863, CVE-2026-87865,
  CVE-2026-87866, CVE-2026-92386, CVE-2026-92387, CVE-2026-92388,
  CVE-2026-92389, CVE-2026-92390, CVE-2026-92391, CVE-2026-92392,
  CVE-2026-94265, CVE-2026-94266, CVE-2026-107928, CVE-2026-107929,
  CVE-2026-111480, CVE-2026-111481, CVE-2026-111482, CVE-2026-111484,
  CVE-2026-111878, CVE-2026-111950, CVE-2026-111951, CVE-2026-111952,
  CVE-2026-111953, CVE-2026-111954, CVE-2026-115528, CVE-2026-124332,
  CVE-2026-124333, CVE-2026-124334, CVE-2026-124335, CVE-2026-125700 and
  CVE-2026-125701). libpng 1.6.59 includes the fix for CVE-2026-46675 and an
  additional memory-safety fix. These vulnerabilities are not known to affect
  the module as shipped, so this is a hardening update that keeps the bundled
  versions current.
