# Accessibility

switchyard-pipe has no graphical interface. It is configured with a text file and used through the command
line. Only the installers on Windows and macOS show windows.

## Using it

- **Commands:** plain text without color. `switchyard-pipe <file> status --json` gives the state in a
  structured form.
- **Language:** messages in English and German.
- **Windows installer:** the standard dialogs of Windows Installer. To install without any dialog, run
  `msiexec /i <file>.msi /qn` in an elevated prompt.

## Known limitations

- **Installer with a dark contrast theme:** the headings and the text of the last page are
  white on a white picture and cannot be read. The buttons, lists and other text are readable. Workaround:
  a light theme, or the installation without dialogs.
- **Diagrams:** the documentation contains Mermaid diagrams, which screen readers may not read in a useful
  way. The text around each diagram says the same; if something is missing there, please report it.
- **Language:** the documentation is in English only.

## Reporting a barrier

If something in switchyard-pipe or its documentation is hard or impossible for you to use, please open a
[bug report](https://github.com/motwok/switchyard-pipe/issues/new?template=bug_report.yml). You do not need to
tell anything about a disability. Helpful, as far as you can:

- what you wanted to do and what happened instead
- the version of switchyard-pipe and your operating system
- the assistive technology you use, if any, and its version

Screenshots and recordings are optional. If a required field of the form does not fit, write "n/a".

Reports get the
[`accessibility`](https://github.com/motwok/switchyard-pipe/issues?q=is%3Aissue+label%3Aaccessibility) label. If
there is a workaround, it is posted in the issue. This is a single-maintainer project, so there is no
promised time for a fix.

## Tested environments

Tested on 2026-12-22 with the screen reader NVDA 2026.3.3 on Windows 11, using the text it speaks and
sends to a braille display:

- Help and an error message in a console window: read out completely.
- First dialog of the Windows installer and its cancel dialog: all controls are reachable with Tab and
  announced with name and type.
- Windows installer up to the button "Install" with the contrast theme "High Contrast Black": usable with the
  limitation named above. With 200 % scaling: all text is complete and readable.

The packages for Linux and macOS were not tested. No other screen reader and no physical braille display has
been tested, and no conformance with a standard such as WCAG is claimed. Reports about what works and what
does not are welcome.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). For changes to output or documentation:

- Output stays readable as plain text, line by line, without color, animation or redrawing.
- Everything can be done without answering a prompt.
- Images get an alternative text (an empty one if they are only decoration), and a diagram is also
  explained in the text.

## Maintenance

The maintainer ([@motwok](https://github.com/motwok)) keeps this page up to date. If something here is
wrong or missing, please open an issue.
