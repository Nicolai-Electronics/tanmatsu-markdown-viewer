# Formatting reference

A second document, so links between local Markdown files can be tried out.
Press escape to go back to [the test document](test.md).

## What is rendered

| Construct        | Written as                       |
| ---------------- | -------------------------------- |
| Heading          | `# Heading` or an `===` underline |
| Bold             | `**bold**`                        |
| Italic           | `*italic*`                        |
| Bold and italic  | `***both***`                      |
| Strikethrough    | `~~struck~~`                      |
| Inline code      | `` `code` ``                      |
| Link             | `[label](target)`                 |
| Autolink         | `<https://example.com>`           |
| Image            | `![alt](picture.png)`             |
| Block quote      | `> quoted`                        |
| List item        | `- item` or `1. item`             |
| Horizontal rule  | `---`                             |

## Nesting

Lists nest by indenting two spaces per level:

- Level one
  - Level two
    - Level three

Block quotes nest by repeating the marker:

> Level one
> > Level two

## Code blocks

Fenced with backticks:

```c
md_document_t* doc = md_document_load(path, width, &style);
```

Or indented by four spaces:

    md_document_free(doc);

## Keys

| Key           | Does                            |
| ------------- | ------------------------------- |
| Up / Down     | Scroll a line                   |
| PgUp / PgDn   | Scroll a page                   |
| Home / End    | Jump to the start or the end    |
| Left / Right  | Select the previous / next link |
| Enter         | Open the selected link          |
| Escape        | Go back                         |
