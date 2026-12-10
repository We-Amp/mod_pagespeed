- **Histogram medians and percentiles now stay within the recorded minimum
  and maximum.** On the histograms page and in its JSON, the median and the
  90th, 95th and 99th percentile were read off the bucket bounds. A histogram
  could show a median below its own minimum (for example, values 116 to 184
  in one 10000-wide bucket gave a median of 92), and tail percentiles far
  below the real values, because the edge of an empty bucket was returned.
  Each estimate is now taken from the bucket that holds the value, and from
  the part of that bucket between the smallest and largest value recorded,
  so it lies between the minimum and the maximum the histogram had when it
  was computed. A percentile is still an estimate: when nearly all values
  fall into one wide bucket, it is spread between that bucket's known ends
  and says little more than the range.
