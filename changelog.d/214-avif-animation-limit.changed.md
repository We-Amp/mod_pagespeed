- **Animations of more than 36 frames are no longer converted to AVIF.** With
  `convert_to_avif_animated` on, an animation of up to 36 frames is converted
  as before. A longer one is now served as animated WebP where
  `convert_to_webp_animated` is on and the client accepts it, and otherwise
  unchanged. `ImageMaxAnimatedFrames` (default 200) still limits both formats
  and cannot raise the AVIF limit.
