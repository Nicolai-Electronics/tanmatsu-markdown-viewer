# Markdown Test Document

This file exists purely as test data - a sample document covering common
Markdown constructs (headers, links, images, tables, lists, emphasis, and
code) for exercising a Markdown parser/renderer.

## Text formatting

Regular text can be **bold**, *italic*, ***bold and italic***, or
`inline code`. It can also contain ~~strikethrough~~ text.

Emphasis nests, so **bold with *italic* inside** and *italic with **bold**
inside* both work, and punctuation stays put: **bold**, *italic*; `code`.
Escapes are respected, so \*this\* is not italic, and snake_case_names are
left alone.

> Blockquotes look like this. They can span
> multiple lines.
>
> > And they can be nested.

## Headers

A setext header
===============

Another setext header
---------------------

### A third-level header

#### A fourth-level header

##### A fifth-level header

## Links

- An external link: [Nicolai Electronics](https://nicolaielectronics.nl/)
- A link with a title: [Tanmatsu badge](https://tanmatsu.badge.team "Tanmatsu badge project")
- A bare URL: <https://github.com/Nicolai-Electronics>
- A relative link to another file: [icons directory](/int/icons/)
- A link to another document: [the formatting reference](formatting.md)

Select links with the left and right keys, then press enter to open one.

## Images

A couple of images referencing existing icon assets in this repository:

![Wi-Fi icon](/int/icons/wifi.png)

![Settings icon](/int/icons/settings.png "Settings")

And a couple more sitting alongside this file in the data folder:

![Tanmatsu](tanmatsu.png "Tanmatsu")

An image can also sit ![Tanmatsu](tanmatsu.png) inside a line of running
text, in which case it wraps along with the words around it.

## Lists

Unordered, with nesting:

- Headers
- Links
  - Inline links
  - Autolinks
    - Even three levels deep
- Images
- Tables

Ordered:

1. Parse the document
2. Render each block
3. Profit

A list item that runs on to the next source line
is joined into a single item, so long entries do not
need to be squeezed onto one line.

## Table

| Feature    | Supported | Notes                          |
| ---------- | :-------: | ------------------------------- |
| Headers    |    Yes    | Levels 1 through 6              |
| Links      |    Yes    | Inline, titled, and bare URLs   |
| Images     |    Yes    | Local and remote                |
| Tables     |    Yes    | With column alignment           |
| Code       |    Yes    | Inline and fenced blocks        |

## Code

Inline: `md_viewer_run()`

Fenced:

```c
void md_viewer_run(char const* path) {
    // ...
}
```

Indented, which works the same way:

    void md_document_free(md_document_t* doc) {
        // ...
    }

## Horizontal rule

---

That's the end of the test document.
