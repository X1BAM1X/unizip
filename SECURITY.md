# Security notes

## Passwords

`uz` does not store passwords. A password is sent to the external tool through
a pseudo-terminal after the tool asks for it, not as a child command-line
argument. Child terminal echo is disabled, so the password is not printed.

The password still exists in `uz` itself in two cases:

- `-p PASSWORD` / `--password PASSWORD` puts it in `uz`'s own command-line
  arguments and shell history
- `--password-stdin` reads it from standard input (the terminal prompt disables
  echo)

Prefer a password file or standard input for scripts:

```bash
uz --password-file /run/user/1000/archive-pw archive.zip
printf '%s\n' "$PW" | uz --password-stdin archive.zip
```

`IFS=` is only relevant if you read a password with `read` yourself:

```bash
IFS= read -rsp 'Password: ' PW; echo
uz --password-stdin archive.zip <<<"$PW"
unset PW
```

The password is still present in process memory, and root or an attached
debugger can inspect it. Passwords submitted through `-p` are visible to other
processes of the same user through process listings or `/proc/<pid>/cmdline`.

`uz` locates external tools through `PATH`. In an untrusted environment, a
malicious `unzip`, `7z`, `unrar`, `unar`, or `lsar` earlier in `PATH` could
receive the password. Run `uz` with a trusted `PATH`.

Encrypted archives without a password fail immediately instead of waiting for
interactive input. If a pseudo-terminal cannot be created, `uz` warns and falls
back to passing the password as a command-line argument. Empty raw tar files are
only detected when named `*.tar`; compressed streams beginning with zero bytes
are treated as data.

## Untrusted archives

`uz` delegates extraction to system tools and does not implement a sandbox.
Archive contents, path traversal, symlinks, and decompression vulnerabilities
are handled by the underlying tools and their versions.

Do not extract untrusted archives as root. If isolation is required, run the
whole operation inside a container, VM, or a dedicated unprivileged user.

## Reporting

Please report security issues privately through GitHub's security advisory
feature, or contact the maintainer without publishing exploit details in a
public issue.
