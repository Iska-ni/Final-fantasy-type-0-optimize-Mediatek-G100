# Translation audit

**Status: not performed.** Requires the supplied image and, ideally, original reference files. The translation version is unidentified; nothing is assumed about which patch was used or whether executable code changed.

To do once inputs exist: compare translated vs reference EBOOT/PRX section by section (headers, `.text`, relocations, import NIDs), list changed archives/fonts/textures by hash, and state whether any executable section differs. Translated resources are never overwritten.
