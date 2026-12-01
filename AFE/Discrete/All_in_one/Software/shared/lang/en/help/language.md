# Language and number format

**Options > Language** switches the language at once; no restart is needed. The choice is kept for the next start.

- Numbers are shown with the decimal separator of the language (English 2.5, Russian 2,5). Input accepts both.
- Saved files (JSON, CSV, profiles, the log export) always use the point, so they read the same in every language.
- A text without a translation is shown in English.
- **Pseudo-language** shows every text with accented letters, lengthened and in brackets. It is for checking that no text is clipped in a layout.

The language files are `shared/lang/<code>.json`, and the help pages `shared/lang/<code>/help`. `shared/check_lang.py` checks them.

See also: [Contents](index).
