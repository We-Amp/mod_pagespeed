- **A file that is compressed more than once is no longer unpacked.** It is
  passed on as the origin sent it, so that one small file cannot use a lot of
  processor time. Affected: 2.13.0 and earlier. Update recommended.
