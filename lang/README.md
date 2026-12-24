# Languages

N64 shows the language Q2 Pod is set to (System settings → Language), in 33 languages besides English. It has no
setting of its own, and it carries its own translations. A text or a language it lacks is in English.
Emulated games keep their own language.

- `<code>.tsv`: the translations, in Q2 Pod's own format: `# <name>`, then `key<TAB>English<TAB>translation`.
  A line's `%` conversions must be the English's.
- `pack.json`: the font and the sizes to draw.
- `<code>.q2l`, `ascii.q2l`: compiled with the letters they need. Only these go on the card.

To correct a translation, edit its `.tsv` and run `python3 tools/langpack.py build <code>` (needs Pillow with Raqm,
the fonts named in the script, and for Arabic arabic-reshaper and python-bidi). CI fails when a `.q2l` is out of date.

Letters are drawn from Exo 2 and Noto Sans CJK Bold (SIL Open Font License 1.1), Loma Bold (TLWG, GPL with font
exception) and DejaVu Sans Bold (Bitstream Vera licence). Common words are from the
[q2-langs](https://github.com/lampsonlnguyen/q2-langs) pack.
