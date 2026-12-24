# Put it online

```
browser --HTTPS 443--> Caddy --> relay, port 8090, only on 127.0.0.1
board ----TLS 443----> Caddy --> relay, port 8443, only on 127.0.0.1
```

You need a Linux server with Docker and [Caddy](https://caddyserver.com), a name that points to it, and ports 80 and 443 open. The board calls the server, so nothing has to be opened at home.

## 1. The relay

```sh
git clone https://github.com/DrunkTrader/exchange-on-chip
cd exchange-on-chip
python3 tools/make_secrets.py
echo "RELAY_USER=$(id -u):$(id -g)" > .env
docker compose up -d --build
docker compose logs
```

`secrets/` holds the relay's key, its certificate and two tokens. Git ignores it. The board needs a copy of `cert.pem` and `chip_token`, so either make the secrets on your PC and copy the folder to the server, or the other way round.

## 2. Caddy

Caddy gets a public certificate for browsers by itself. The board trusts only the relay's own certificate and asks for the name `exchange-relay`, so Caddy needs that one too:

```sh
sudo install -d -o root -g caddy -m 750 /etc/caddy/exchange
sudo install -o root -g caddy -m 640 secrets/cert.pem secrets/key.pem /etc/caddy/exchange/
```

Add this to `/etc/caddy/Caddyfile`, with your own name:

```
exchange.example.com {
	# The board.
	reverse_proxy /chip https://127.0.0.1:8443 {
		transport http {
			tls_server_name exchange-relay
			tls_trust_pool file /etc/caddy/exchange/cert.pem
		}
	}
	# Everybody else. The relay believes this header, so it must be replaced and never passed on.
	reverse_proxy 127.0.0.1:8090 {
		header_up X-Forwarded-For {remote_host}
	}
}

# Only here for its certificate, which Caddy shows to a client that asks for this name.
https://exchange-relay {
	tls /etc/caddy/exchange/cert.pem /etc/caddy/exchange/key.pem
	respond 404
}
```

```sh
sudo caddy validate --config /etc/caddy/Caddyfile && sudo systemctl reload caddy
```

## 3. The board

Store the new address once over USB, as in [BUILD.md](BUILD.md#3-the-board): `provision.py PORT exchange.example.com:443`. From then on it connects by itself whenever it has power and Wi-Fi.

## 4. The page on GitHub Pages (optional)

The relay serves the page too, so this is only for a nicer address. Set the repository variable `RELAY_HOST` to the relay's name, switch Pages to "GitHub Actions", and `.github/workflows/pages.yml` does the rest at each push.

## Running it

Admin commands work only on the server itself:

```sh
curl -X POST -H "Authorization: Bearer $(cat secrets/admin_token)" http://127.0.0.1:8090/admin/pause
```

`pause` stops trading, `resume` goes on, `reset` starts a new season.

| What | How |
|---|---|
| See what happens | `docker compose logs -f` |
| Update | `git pull && docker compose up -d --build` |
| Stop | `docker compose down` |
| New secrets | delete `secrets/`, make new ones, copy them to Caddy again, run `provision.py` again |

A restart of the relay starts a new season, because visitors live only in its memory. A restart of the board does too, because the book lives only in the chip's.
