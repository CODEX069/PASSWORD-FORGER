# Password Generator with help of C

This project runs a small local web server written in C. Open it in a browser, choose your password rules, generate a strong password, and optionally save it with a name.

## Features

- Browser-based UI with a landing page and generator page
- Password length control
- Lowercase, uppercase, numbers, and symbols options
- Strong password generation in C using `/dev/urandom`
- Optional local saving to `data/saved_passwords.txt`


## Run

```bash
./password_server
```

The app starts on `http://127.0.0.1:8080`.

You can also choose a custom port:

```bash
./password_server 9090
```

## Saved Passwords

If you enter a password name before generating, the  password will be saved at:

```text
data/saved_passwords.txt
```
