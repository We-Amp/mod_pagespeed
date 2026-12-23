- After the optimizer emptied its whole cache, a server process that had been idle could still
  serve one old page, at any later time, and a response that was on its way at that moment could
  be stored again. Now an old page can be served for about one second after the cache was
  emptied, and a response that started before is not stored.
