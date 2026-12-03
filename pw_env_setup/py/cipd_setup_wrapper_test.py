# Copyright 2026 The Pigweed Authors
#
# Licensed under the Apache License, Version 2.0 (the "License"); you may not
# use this file except in compliance with the License. You may obtain a copy of
# the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
# WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
# License for the specific language governing permissions and limitations under
# the License.
"""Tests for pw_env_setup.cipd_setup.wrapper."""

from collections.abc import Sequence
import http.client
import io
import os
import ssl
import unittest
from unittest import mock

from pw_env_setup.cipd_setup import wrapper


class _FakeResponse:
    """Minimal http.client.HTTPResponse stub."""

    def __init__(
        self,
        status: int,
        reason: str = '',
        body: bytes = b'',
        headers: dict[str, str] | None = None,
        read_error: Exception | None = None,
    ) -> None:
        self.status = status
        self.reason = reason
        self._body = body
        self._headers = {k.lower(): v for k, v in (headers or {}).items()}
        self._read_error = read_error

    def read(self) -> bytes:
        if self._read_error is not None:
            raise self._read_error
        return self._body

    def getheader(self, name: str, default: str | None = None) -> str | None:
        return self._headers.get(name.lower(), default)


def _ok(body: bytes) -> _FakeResponse:
    return _FakeResponse(200, 'OK', body)


def _redirect(location: str) -> _FakeResponse:
    return _FakeResponse(302, 'Found', headers={'Location': location})


class _FakeConnection:
    """Minimal http.client.HTTPSConnection stub recording requests."""

    def __init__(self, outcomes: Sequence[_FakeResponse | Exception]) -> None:
        self._outcomes = list(outcomes)
        self.requests: list[tuple[str, str]] = []
        self.closed = False

    def request(self, method: str, path: str) -> None:
        self.requests.append((method, path))

    def getresponse(self) -> _FakeResponse:
        outcome = self._outcomes.pop(0)
        if isinstance(outcome, Exception):
            raise outcome
        return outcome

    def close(self) -> None:
        self.closed = True


class HttpsConnectWithProxyTest(unittest.TestCase):
    """Tests for wrapper.https_connect_with_proxy."""

    def test_direct_connection_uses_timeout(self) -> None:
        self.enterContext(mock.patch.dict(os.environ, {}, clear=True))
        mock_https_connection = self.enterContext(
            mock.patch.object(
                wrapper.httplib,
                'HTTPSConnection',
                autospec=True,
                spec_set=True,
            )
        )
        conn = wrapper.https_connect_with_proxy(wrapper.CIPD_HOST)
        self.assertIs(conn, mock_https_connection.return_value)
        mock_https_connection.assert_called_once_with(
            wrapper.CIPD_HOST, timeout=60
        )

    def test_proxy_connection_uses_timeout_and_tunnel(self) -> None:
        env = {'HTTPS_PROXY': 'https://user:pass@proxy.example.com:8443'}
        self.enterContext(mock.patch.dict(os.environ, env, clear=True))
        mock_https_connection = self.enterContext(
            mock.patch.object(
                wrapper.httplib,
                'HTTPSConnection',
                autospec=True,
                spec_set=True,
            )
        )
        conn = wrapper.https_connect_with_proxy(wrapper.CIPD_HOST)
        mock_https_connection.assert_called_once_with(
            'proxy.example.com', 8443, timeout=60
        )
        conn.set_tunnel.assert_called_once()
        tunnel_host, tunnel_port, headers = conn.set_tunnel.call_args.args
        self.assertEqual(tunnel_host, wrapper.CIPD_HOST)
        self.assertEqual(tunnel_port, 443)
        self.assertIn('Proxy-Authorization', headers)


class ClientBytesTest(unittest.TestCase):
    """Tests for wrapper.client_bytes."""

    def setUp(self) -> None:
        self.mock_platform_arch_normalized: mock.MagicMock = self.enterContext(
            mock.patch.object(
                wrapper,
                'platform_arch_normalized',
                autospec=True,
                spec_set=True,
                return_value='linux-amd64',
            )
        )
        self.mock_sleep: mock.MagicMock = self.enterContext(
            mock.patch.object(
                wrapper.time, 'sleep', autospec=True, spec_set=True
            )
        )

    @staticmethod
    def _run_client_bytes(
        connections: Sequence[_FakeConnection],
        stderr: io.StringIO | None = None,
    ) -> tuple[bytes, list[str]]:
        hosts: list[str] = []
        remaining = list(connections)

        def fake_connect(host: str) -> _FakeConnection:
            hosts.append(host)
            return remaining.pop(0)

        err = stderr if stderr is not None else io.StringIO()
        with (
            mock.patch.object(
                wrapper,
                'https_connect_with_proxy',
                autospec=True,
                spec_set=True,
                side_effect=fake_connect,
            ),
            mock.patch.object(wrapper.sys, 'stderr', err),
        ):
            data = wrapper.client_bytes()
        return data, hosts

    def test_direct_200_success(self) -> None:
        conn = _FakeConnection([_ok(b'cipd-binary')])
        data, hosts = self._run_client_bytes([conn])
        self.assertEqual(data, b'cipd-binary')
        self.assertEqual(hosts, [wrapper.CIPD_HOST])
        self.assertTrue(conn.closed)
        self.mock_sleep.assert_not_called()

    def test_follows_cross_host_redirect_and_closes_connections(self) -> None:
        cipd_conn = _FakeConnection(
            [_redirect('https://storage.googleapis.com/bucket/cipd?sig=1')]
        )
        gcs_conn = _FakeConnection([_ok(b'gcs-binary')])
        data, hosts = self._run_client_bytes([cipd_conn, gcs_conn])
        self.assertEqual(data, b'gcs-binary')
        self.assertEqual(hosts, [wrapper.CIPD_HOST, 'storage.googleapis.com'])
        self.assertEqual(gcs_conn.requests, [('GET', '/bucket/cipd?sig=1')])
        self.assertTrue(cipd_conn.closed)
        self.assertTrue(gcs_conn.closed)
        self.mock_sleep.assert_not_called()

    def test_redirect_without_path_defaults_to_root(self) -> None:
        cipd_conn = _FakeConnection(
            [_redirect('https://storage.googleapis.com?sig=1')]
        )
        gcs_conn = _FakeConnection([_ok(b'gcs-binary')])
        data, _ = self._run_client_bytes([cipd_conn, gcs_conn])
        self.assertEqual(data, b'gcs-binary')
        self.assertEqual(gcs_conn.requests, [('GET', '/?sig=1')])
        self.mock_sleep.assert_not_called()

    def test_retries_transient_http_statuses(self) -> None:
        for status, reason in (
            (408, 'Request Timeout'),
            (429, 'Too Many Requests'),
            (500, 'Internal Server Error'),
            (502, 'Bad Gateway'),
            (503, 'Service Unavailable'),
            (504, 'Gateway Timeout'),
        ):
            with self.subTest(status=status):
                self.mock_sleep.reset_mock()
                stderr = io.StringIO()
                conns = [
                    _FakeConnection([_FakeResponse(status, reason)]),
                    _FakeConnection([_ok(b'ok')]),
                ]
                data, hosts = self._run_client_bytes(conns, stderr=stderr)
                self.assertEqual(data, b'ok')
                self.assertEqual(hosts, [wrapper.CIPD_HOST, wrapper.CIPD_HOST])
                self.assertTrue(all(c.closed for c in conns))
                self.mock_sleep.assert_called_once_with(2)
                self.assertIn(f'HTTP {status} {reason}', stderr.getvalue())
                self.assertIn('attempt 1/4', stderr.getvalue())

    def test_retry_after_redirect_restarts_from_cipd_host(self) -> None:
        """Retries restart at CIPD_HOST so expired signed GCS URLs refresh."""
        stderr = io.StringIO()
        attempt1_cipd = _FakeConnection(
            [_redirect('https://storage.googleapis.com/obj?sig=expired')]
        )
        attempt1_gcs = _FakeConnection(
            [_FakeResponse(503, 'Service Unavailable')]
        )
        attempt2_cipd = _FakeConnection(
            [_redirect('https://storage.googleapis.com/obj?sig=fresh')]
        )
        attempt2_gcs = _FakeConnection([_ok(b'fresh')])
        conns = [attempt1_cipd, attempt1_gcs, attempt2_cipd, attempt2_gcs]

        data, hosts = self._run_client_bytes(conns, stderr=stderr)
        self.assertEqual(data, b'fresh')
        self.assertEqual(
            hosts,
            [
                wrapper.CIPD_HOST,
                'storage.googleapis.com',
                wrapper.CIPD_HOST,
                'storage.googleapis.com',
            ],
        )
        self.assertEqual(attempt2_gcs.requests, [('GET', '/obj?sig=fresh')])
        self.assertTrue(all(c.closed for c in conns))
        self.mock_sleep.assert_called_once_with(2)
        self.assertIn('https://storage.googleapis.com', stderr.getvalue())

    def test_retries_transient_transport_errors(self) -> None:
        for exc in (
            TimeoutError('timed out'),
            ConnectionResetError('reset by peer'),
            http.client.RemoteDisconnected('remote closed'),
            http.client.IncompleteRead(b'partial', 100),
            ssl.SSLEOFError('unexpected eof'),
            ssl.SSLZeroReturnError('tls closed'),
            ssl.SSLSyscallError('syscall error'),
        ):
            with self.subTest(exc=type(exc).__name__):
                self.mock_sleep.reset_mock()
                stderr = io.StringIO()
                if isinstance(exc, http.client.IncompleteRead):
                    first = _FakeConnection(
                        [_FakeResponse(200, 'OK', read_error=exc)]
                    )
                else:
                    first = _FakeConnection([exc])
                second = _FakeConnection([_ok(b'ok')])
                data, _ = self._run_client_bytes([first, second], stderr=stderr)
                self.assertEqual(data, b'ok')
                self.assertTrue(first.closed)
                self.assertTrue(second.closed)
                self.mock_sleep.assert_called_once_with(2)
                self.assertIn(type(exc).__name__, stderr.getvalue())

    def test_gives_up_after_max_attempts_with_exponential_backoff(self) -> None:
        stderr = io.StringIO()
        conns = [
            _FakeConnection([_FakeResponse(503, 'Service Unavailable')])
            for _ in range(4)
        ]
        with self.assertRaises(Exception) as ctx:
            self._run_client_bytes(conns, stderr=stderr)

        self.assertTrue(all(c.closed for c in conns))
        self.assertEqual(
            self.mock_sleep.call_args_list,
            [mock.call(2), mock.call(4), mock.call(8)],
        )
        err_msg = str(ctx.exception)
        self.assertIn(
            f'failed to download client from https://{wrapper.CIPD_HOST}/',
            err_msg,
        )
        self.assertIn('HTTP 503 Service Unavailable', err_msg)

    def test_does_not_retry_non_retryable_4xx_and_reports_redirect_host(
        self,
    ) -> None:
        cipd_conn = _FakeConnection(
            [_redirect('https://storage.googleapis.com/obj?sig=1')]
        )
        gcs_conn = _FakeConnection([_FakeResponse(403, 'Forbidden')])
        with self.assertRaises(Exception) as ctx:
            self._run_client_bytes([cipd_conn, gcs_conn])

        self.mock_sleep.assert_not_called()
        self.assertTrue(cipd_conn.closed)
        self.assertTrue(gcs_conn.closed)
        err_msg = str(ctx.exception)
        self.assertIn(
            'failed to download client from '
            'https://storage.googleapis.com/obj?sig=1',
            err_msg,
        )
        self.assertIn('HTTP 403 Forbidden', err_msg)

    def test_does_not_retry_ssl_error(self) -> None:
        for exc in (
            ssl.SSLError('ssl error'),
            ssl.SSLCertVerificationError('cert verify failed'),
        ):
            with self.subTest(exc=type(exc).__name__):
                self.mock_sleep.reset_mock()
                stderr = io.StringIO()
                conn = _FakeConnection([exc])
                with self.assertRaises(type(exc)):
                    self._run_client_bytes([conn], stderr=stderr)

                self.mock_sleep.assert_not_called()
                self.assertTrue(conn.closed)
                self.assertIn('SSL error in Python', stderr.getvalue())

    def test_fails_fast_on_excessive_redirects(self) -> None:
        redirects = [
            _redirect(f'https://{wrapper.CIPD_HOST}/loop?i={i}')
            for i in range(10)
        ]
        conn = _FakeConnection(redirects)
        with self.assertRaises(Exception) as ctx:
            self._run_client_bytes([conn])

        self.mock_sleep.assert_not_called()
        self.assertTrue(conn.closed)
        self.assertIn('exceeded 10 redirects', str(ctx.exception))

    def test_fails_fast_on_redirect_without_location(self) -> None:
        conn = _FakeConnection([_FakeResponse(302, 'Found')])
        with self.assertRaises(Exception) as ctx:
            self._run_client_bytes([conn])

        self.mock_sleep.assert_not_called()
        self.assertTrue(conn.closed)
        self.assertIn('missing Location header', str(ctx.exception))

    def test_unsupported_platform_fails_without_connecting(self) -> None:
        self.mock_platform_arch_normalized.return_value = 'plan9-mips'
        mock_connect = self.enterContext(
            mock.patch.object(
                wrapper,
                'https_connect_with_proxy',
                autospec=True,
                spec_set=True,
            )
        )
        with self.assertRaises(wrapper.UnsupportedPlatform):
            wrapper.client_bytes()
        mock_connect.assert_not_called()
        self.mock_sleep.assert_not_called()


if __name__ == '__main__':
    unittest.main()
