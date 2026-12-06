# Monocypher (vendored)

- Version: 4.0.3
- Source: https://monocypher.org/download/monocypher-4.0.3.tar.gz
- SHA-512 of the tarball (matches monocypher.org/download/monocypher-4.0.3.tar.gz.sha512):
  `40904ada5c7ee4f7741733e38b69a30a4b0561cbffba5ffe7c2dce16136d540251ec0d9056ff606510d3b5b708fb8a40db7e0870d4a0b2dc17ba2bfb880f8965`
- Licence: BSD-2-Clause or CC0-1.0, at our choice; see LICENCE.md. We use it
  under BSD-2-Clause and keep its notice.
- Files: `src/monocypher.{c,h}` and `src/optional/monocypher-ed25519.{c,h}`,
  copied unchanged. The optional file adds standard Ed25519 (with SHA-512),
  which AIROX-R uses to verify signed confirmation tokens.

Do not edit these files. To update, replace them with a newer release and
update the version and checksum above.
