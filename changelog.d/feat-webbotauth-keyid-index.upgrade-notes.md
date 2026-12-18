- Web Bot Auth with fetched key directories: on the first start after the
  upgrade no key index exists yet, so keys from fetched directories are used
  only after the first refresh of each directory, plus up to 5 seconds.
