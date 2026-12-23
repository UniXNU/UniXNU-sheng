// SPDX-License-Identifier: MIT
// Adds labels to a dictionary of launchd's job lists (XML property lists, label -> true). Text only, so the host test runs it as it is.
#pragma once

// Adds <key>label</key><true/> for each comma-separated label that `text` does not name yet, whatever its value there. The dictionary
// is the one that follows `anchor`, or the first one when `anchor` is NULL. Returns the number of labels added, -1 when there is no
// such dictionary, or -2 when the result does not fit; `text` is then unusable.
static inline int launchd_job_list_add(char *text, size_t capacity, const char *anchor, const char *labels)
{
	static const char open_tag[] = "<dict>", empty_tag[] = "<dict/>", both_tags[] = "<dict></dict>";
	static const char head[] = "<key>", tail[] = "</key>", value[] = "<true/>";
	size_t length = strlen(text);
	char *at = strnstr(text, anchor ? anchor : "<dict", length);
	int added = 0;

	if (!at) {
		return -1;
	}
	if (anchor) {
		at += strlen(anchor);
		while (*at == ' ' || *at == '\t' || *at == '\r' || *at == '\n') {
			++at;
		}
	}
	if (!strncmp(at, empty_tag, sizeof(empty_tag) - 1)) {
		const size_t grow = sizeof(both_tags) - sizeof(empty_tag);
		if (length + grow >= capacity) {
			return -2;
		}
		memmove(at + sizeof(both_tags) - 1, at + sizeof(empty_tag) - 1, length - (size_t)(at - text) - (sizeof(empty_tag) - 1) + 1);
		memcpy(at, both_tags, sizeof(both_tags) - 1);
		length += grow;
	} else if (strncmp(at, open_tag, sizeof(open_tag) - 1)) {
		return -1;
	}
	at += sizeof(open_tag) - 1;

	for (const char *label = labels; *label;) {
		const char *end = label;
		while (*end && *end != ',') {
			++end;
		}
		const size_t size = (size_t)(end - label);
		int known = size == 0;
		for (const char *key = text; !known && (key = strnstr(key, head, strlen(key))); ) {
			key += sizeof(head) - 1;
			known = !strncmp(key, label, size) && !strncmp(key + size, tail, sizeof(tail) - 1);
		}
		if (!known) {
			const size_t keyed = sizeof(head) - 1 + size + sizeof(tail) - 1, entry = keyed + sizeof(value) - 1;
			if (length + entry >= capacity) {
				return -2;
			}
			memmove(at + entry, at, length - (size_t)(at - text) + 1);
			memcpy(at, head, sizeof(head) - 1);
			memcpy(at + sizeof(head) - 1, label, size);
			memcpy(at + sizeof(head) - 1 + size, tail, sizeof(tail) - 1);
			memcpy(at + keyed, value, sizeof(value) - 1);
			at += entry;
			length += entry;
			++added;
		}
		label = *end ? end + 1 : end;
	}
	return added;
}
