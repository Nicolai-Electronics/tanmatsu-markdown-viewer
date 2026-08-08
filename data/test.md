# Markdown Test Document

This file exists purely as test data - a sample document covering common
Markdown constructs (headers, links, images, tables, lists, emphasis, and
code) for exercising a Markdown parser/renderer.

## Text formatting

Regular text can be **bold**, *italic*, ***bold and italic***, or
`inline code`. It can also contain ~~strikethrough~~ text.

> Blockquotes look like this. They can span
> multiple lines.

## Headers

### A third-level header

#### A fourth-level header

##### A fifth-level header

## Links

- An external link: [Nicolai Electronics](https://nicolaielectronics.nl/)
- A link with a title: [Tanmatsu badge](https://tanmatsu.badge.team "Tanmatsu badge project")
- A bare URL: <https://github.com/Nicolai-Electronics>
- A relative link to another file: [icons directory](/int/icons/)

## Images

A couple of images referencing existing icon assets in this repository:

![Wi-Fi icon](/int/icons/wifi.png)

![Settings icon](/int/icons/settings.png "Settings")

And a couple more sitting alongside this file in the data folder:

![Tanmatsu](tanmatsu.png "Tanmatsu")

## Lists

Unordered:

- Headers
- Links
- Images
- Tables

Ordered:

1. Parse the document
2. Render each block
3. Profit

## Table

| Feature    | Supported | Notes                          |
| ---------- | :-------: | ------------------------------- |
| Headers    |    Yes    | Levels 1 through 6              |
| Links      |    Yes    | Inline, titled, and bare URLs   |
| Images     |    Yes    | Local and remote                |
| Tables     |    Yes    | With column alignment           |
| Code       |    Yes    | Inline and fenced blocks        |

## Code

Inline: `menu_pgui_home()`

Fenced:

```c
void menu_news(void) {
    // ...
}
```

## Horizontal rule

---

That's the end of the test document.
