# Pyro cockpit: retail refinement study

This is an asset-only alternative for the Pyro, based on the retail OOF and bitmaps. It does not use the earlier cockpit designs. The original left and right monitor openings, asymmetric brows, copper guards, wrap placement, rail routing, sill panels, and central status instrument are the design references.

- The monitor shells retain the stock UV map. The bronze guard, paired lines and brass wraps have shallow relief attached to that map. The depth fades to zero at the edge of the skin.
- The diagonal arms follow the retail path with rounded cross sections. Only the monitor ends turn inward to meet small sockets on the side returns, around the original folding axes.
- The black pressed panels in the side sills gain recessed wells. The central instrument interpolates **between** the authored clock positions, leaving its flattened profile and all gauge planes in place.
- Only the texture-name chunk and seven shell/arm submodel chunks change. The original animation chunks, pivots, helper objects, live gauge geometry, canopy, and unmodified submodels are copied from the retail asset.

To generate in an **empty staging directory**, install NumPy, SciPy and OpenCV for Python, then run:

```
python tools/refine_pyro.py "C:/path/to/retail" "C:/path/to/empty/staging"
```

For an isolated test, place the generated files in a **private runtime** alongside its game executable. The loose `extra.gam` extends the retail EXTRA13 table; it is not an installer and must not overwrite a user's modded table. No retail assets or bundled game data are redistributed by this generator.

Compared in-engine against the same save, frame 60, headlight enabled at 3840×2160, with a separate closing-animation sample. This is a visual study, not approval for a default change, the other ships, or every animation pose.
