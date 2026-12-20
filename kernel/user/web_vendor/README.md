# Bundled browser dependencies and fixtures

- **stb_image 2.34**: [upstream pin](https://github.com/nothings/stb/blob/21866938dc8288aec83f31bb02e655a0d3847cd7/stb_image.h).
  Select the MIT license included at the end of the header. Source SHA-256:
  **dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020**.
  The hash identifies the unmodified upstream source. The KOs copy has one
  local patch (CodeQL #8): compute the progressive JPEG coefficient
  initialization size in `size_t` from the first multiplication. The
  preceding checked allocation still bounds the same byte count.
  The separate KOs wrapper compiles only PNG/JPEG and replaces allocation. Upstream
  recommends considering Wuffs for hostile input; this KOs port is only
  for trusted bundled assets and is not approved for network content.
- **font8x8 extended Latin**: [upstream pin](https://github.com/dhepper/font8x8/blob/8e279d2d864e79128e96188a6b9526cfa3fbfef9/font8x8_ext_latin.h).
  Daniel Hepper / Marcel Sondaar, public domain as documented in the
  source. The bitmap bytes are in **web_font.c** with a const unsigned
  table and the original source notice. Original SHA-256:
  **e0582e9a6b3f85dbb983c72d95c9a50c3547ad5e895d16ef167e20777d053f1b**.
- **fixture.jpg**: original synthetic 64×32 image, two solid color bands
  (blue and yellow), exported with Windows System.Drawing. No external
  image assets. **tools/browser_media_fixtures.py** emits its C array,
  the synthetic PNG and intentionally invalid fixtures. No image
  generation or network access is required when compiling KOs.
