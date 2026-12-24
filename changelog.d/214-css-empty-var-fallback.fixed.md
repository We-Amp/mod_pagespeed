- **CSS: an empty fallback in `var()` is no longer lost.** Tailwind CSS v4
  writes `filter: var(--tw-blur, ) var(--tw-brightness, )`, in which a variable
  that is not set counts as nothing. The CSS minifier wrote `var(--tw-blur)`,
  and browsers then drop the whole declaration, so filter, backdrop filter,
  transform and numeric font utilities could stop working. The comma is now
  kept, also in other functions.
