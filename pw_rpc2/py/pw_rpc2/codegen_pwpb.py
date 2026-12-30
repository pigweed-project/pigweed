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
"""Generates C++ code with pw_protobuf message types for pw_rpc2 services."""

import dataclasses
import os
from typing import Iterable, Sequence

from google.protobuf import descriptor_pb2

from pw_codegen import OutputFile
from pw_protobuf.symbol_name_mapping import fix_cc_identifier

from pw_rpc2.codegen_common import (
    CLIENT_BASE,
    CodeGenerator,
    Method,
    MethodType,
    Param,
    ServerParams,
    Service,
    cpp_namespace,
    generate_headers,
    hex_id,
    write_reserve_method,
    write_start_timeout_method,
    write_timeout_reserve_method,
    write_timeout_start_methods,
)


@dataclasses.dataclass(frozen=True)
class _PwpbMessage:
    namespace: str  # The pwpb namespace of the message, without leading ::.
    proto_file: str  # The .proto file that defines the message.

    @property
    def struct(self) -> str:
        return f'::{self.namespace}::Message'

    @property
    def header(self) -> str:
        return f'"{os.path.splitext(self.proto_file)[0]}.pwpb.h"'


def _pwpb_messages(
    files: Iterable[descriptor_pb2.FileDescriptorProto],
) -> dict[str, _PwpbMessage]:
    """Maps fully qualified proto message names to their pwpb C++ names.

    The pwpb codegen places a message `pkg.Msg.Nested` in the namespace
    `pkg::pwpb::Msg::Nested`, or `Msg::Nested` if the file has no package.
    """
    messages: dict[str, _PwpbMessage] = {}

    def add(
        proto_file: str,
        prefix: str,
        namespace: str,
        message_types: Iterable[descriptor_pb2.DescriptorProto],
    ) -> None:
        for message in message_types:
            name = f'{prefix}.{message.name}'
            cpp_name = fix_cc_identifier(message.name)
            nested = f'{namespace}::{cpp_name}' if namespace else cpp_name
            messages[name] = _PwpbMessage(nested, proto_file)
            add(proto_file, name, nested, message.nested_type)

    for file in files:
        package = f'.{file.package}' if file.package else ''
        namespace = cpp_namespace(file.package, 'pwpb') if file.package else ''
        add(file.name, package, namespace, file.message_type)

    return messages


class PwpbCodeGenerator(CodeGenerator):
    """Generates code for services with pw_protobuf message structs."""

    def __init__(
        self,
        proto_file: descriptor_pb2.FileDescriptorProto,
        all_files: Sequence[descriptor_pb2.FileDescriptorProto],
    ) -> None:
        super().__init__('pwpb')
        self._messages = _pwpb_messages([proto_file, *all_files])

    def _message(self, proto_name: str) -> _PwpbMessage:
        try:
            return self._messages[proto_name]
        except KeyError:
            raise ValueError(
                f"Message type '{proto_name}' was not found in the .proto "
                'file or its imports.'
            ) from None

    def _used_messages(self, services: Sequence[Service]) -> list[_PwpbMessage]:
        used = {
            self._message(proto_name)
            for service in services
            for method in service.methods
            for proto_name in (method.request_type, method.response_type)
        }
        return sorted(used, key=lambda message: message.namespace)

    def includes(self, services: Sequence[Service]) -> Iterable[str]:
        yield '"pw_rpc2/internal/pwpb_serialize.h"'
        for message in self._used_messages(services):
            yield message.header

    def request_type(self, method: Method) -> str:
        return self._message(method.request_type).struct

    def response_type(self, method: Method) -> str:
        return self._message(method.response_type).struct

    def _types(self, method: Method) -> tuple[str, str]:
        return self.request_type(method), self.response_type(method)

    def server_params(self, method: Method) -> ServerParams:
        req, resp = self._types(method)
        first = (
            Param(req, 'request')
            if method.has_single_request
            else Param(f'::pw::rpc2::Reader<{req}>', 'reader')
        )
        writer = (
            'UnaryWriter'
            if method.type in (MethodType.UNARY, MethodType.CLIENT_STREAMING)
            else 'Writer'
        )
        return ServerParams(
            first, Param(f'::pw::rpc2::{writer}<{resp}>', 'writer')
        )

    def write_client_method(self, output: OutputFile, method: Method) -> None:
        name = method.cpp_name
        req, resp = self._types(method)
        method_id = hex_id(method.id)

        def write_future(future: str) -> None:
            output.write_line(f'[[nodiscard]] ::pw::rpc2::{future}<')
            with output.indent(4):
                output.write_line(f'{req},')
                output.write_line(f'{resp}>')

        if method.has_single_request:
            if method.type is MethodType.UNARY:
                future = 'UnaryFuture'
                call = 'CallUnary'
            else:
                future = 'ServerStreamFuture'
                call = 'CallServerStream'

            # The request is copied or moved into the future, which serializes
            # it when polled. Messages with callback fields cannot be copied,
            # since copying a pw_protobuf message drops its callbacks.
            output.write_line('template <')
            with output.indent(4):
                output.write_line(f'typename PwInternal_Request = {req},')
                output.write_line(
                    'typename = ::pw::rpc2::internal::EnableIfCopyableMessage<'
                )
                output.write_line('    PwInternal_Request>>')
            write_future(future)
            output.write_line(f'{name}(')
            output.write_line(f'    const {req}& request) const {{')
            with output.indent():
                output.write_line(f'return {CLIENT_BASE}::{call}<')
                with output.indent(4):
                    output.write_line(f'{req},')
                    output.write_line(f'{resp}>(')
                    output.write_line(f'{method_id}, request);')
            output.write_line('}')
            output.write_line()

            write_future(future)
            output.write_line(f'{name}(')
            output.write_line(f'    {req}&& request) const {{')
            with output.indent():
                output.write_line(f'return {CLIENT_BASE}::{call}<')
                with output.indent(4):
                    output.write_line(f'{req},')
                    output.write_line(f'{resp}>(')
                    output.write_line(f'{method_id}, ::std::move(request));')
            output.write_line('}')
            output.write_line()

            _write_request_timeout_methods(output, name, req)

            write_reserve_method(output, self, method)
            return

        if method.type is MethodType.CLIENT_STREAMING:
            future = 'ClientStreamFuture'
            call = 'CallClientStream'
        else:
            future = 'BidiStreamFuture'
            call = 'CallBidiStream'

        write_future(future)
        output.write_line(f'{name}() const {{')
        with output.indent():
            output.write_line(f'return {CLIENT_BASE}::{call}<')
            with output.indent(4):
                output.write_line(f'{req},')
                output.write_line(f'{resp}>({method_id});')
        output.write_line('}')
        output.write_line()

        write_start_timeout_method(output, name)

    def write_timeout_client_method(
        self, output: OutputFile, method: Method
    ) -> None:
        if method.has_single_request:
            _write_timeout_client_request_methods(
                output, method, self.request_type(method)
            )
            write_timeout_reserve_method(output, method)
            return
        write_timeout_start_methods(output, method)


def _write_timeout_client_request_methods(
    output: OutputFile, method: Method, req: str
) -> None:
    """Writes `TimeoutClient::Method(...)` for a single-request pwpb method.

    Each copy and move overload comes in three forms: using the client's default
    timeouts, overriding the unary/start timeout while keeping the client's time
    provider and stream timeouts, and overriding both the unary/start timeout
    and time provider.
    """
    name = method.cpp_name
    wrap = (
        'WrapUnary' if method.type is MethodType.UNARY else 'WrapServerStream'
    )
    copy_arg = 'static_cast<const PwInternal_Request&>(request)'
    move_arg = '::std::move(request)'

    def write_copy_template() -> None:
        output.write_line('template <')
        with output.indent(4):
            output.write_line(f'typename PwInternal_Request = {req},')
            output.write_line(
                'typename = ::pw::rpc2::internal::EnableIfCopyableMessage<'
            )
            output.write_line('    PwInternal_Request>>')

    def write_overload(
        copyable: bool,
        request_param: str,
        request_arg: str,
        extra_params: Sequence[str],
        extra_args: Sequence[str],
    ) -> None:
        if copyable:
            write_copy_template()
        output.write_line(f'[[nodiscard]] auto {name}(')
        with output.indent(4):
            params = [request_param, *extra_params]
            for i, param in enumerate(params):
                suffix = ',' if i < len(params) - 1 else ') const {'
                output.write_line(f'{param}{suffix}')
        call = (
            f'PwInternal_TimeoutClientBase::service_client().{name}'
            f'({request_arg})'
        )
        with output.indent():
            if not extra_args:
                output.write_line(
                    f'return PwInternal_TimeoutClientBase::{wrap}({call});'
                )
            else:
                output.write_line(
                    f'return PwInternal_TimeoutClientBase::{wrap}('
                )
                with output.indent(4):
                    args = [call, *extra_args]
                    for i, arg in enumerate(args):
                        suffix = ',' if i < len(args) - 1 else ');'
                        output.write_line(f'{arg}{suffix}')
        output.write_line('}')
        output.write_line()

    for copyable, request_param, request_arg in (
        (True, f'const {req}& request', copy_arg),
        (False, f'{req}&& request', move_arg),
    ):
        write_overload(copyable, request_param, request_arg, (), ())
        write_overload(
            copyable,
            request_param,
            request_arg,
            ('::pw::chrono::SystemClock::duration timeout',),
            ('timeout',),
        )
        write_overload(
            copyable,
            request_param,
            request_arg,
            (
                '::pw::chrono::SystemClock::duration timeout',
                '::pw::async2::TimeProvider<::pw::chrono::SystemClock>& '
                'time_provider',
            ),
            ('timeout', 'time_provider'),
        )


def _write_request_timeout_methods(
    output: OutputFile, name: str, req: str
) -> None:
    """Writes the overloads of a single-request method that take a timeout.

    The overloads wrap the regular call in `pw::rpc2::WithTimeout`, so the
    future resolves to `kDeadlineExceeded` if it does not complete in time. For
    a unary method that covers the whole call, which is cancelled. For a
    server-streaming method it covers only starting the call. The time provider
    defaults to the system clock. As with the regular call, one overload copies
    the request and one moves it.

    The calls are qualified with `this->`, since a method may have the same
    name as a parameter (`request`, `timeout` or `time_provider`), which would
    hide it.
    """

    def write_params(request_param: str) -> None:
        with output.indent(4):
            output.write_line(f'{request_param},')
            output.write_line('::pw::chrono::SystemClock::duration timeout,')
            output.write_line(
                '::pw::async2::TimeProvider<::pw::chrono::SystemClock>& '
                'time_provider ='
            )
            output.write_line(
                '    ::pw::async2::GetSystemTimeProvider()) const {'
            )

    output.write_line('template <')
    with output.indent(4):
        output.write_line(f'typename PwInternal_Request = {req},')
        output.write_line(
            'typename = ::pw::rpc2::internal::EnableIfCopyableMessage<'
        )
        output.write_line('    PwInternal_Request>>')
    output.write_line(f'[[nodiscard]] auto {name}(')
    write_params(f'const {req}& request')
    with output.indent():
        # Cast to the template parameter so the call is dependent and only
        # checked when instantiated (messages with callbacks have no copying
        # overload to call). Qualify with `this->` so a method named `request`,
        # `timeout`, or `time_provider` is not hidden by the parameter.
        output.write_line(
            f'return ::pw::rpc2::WithTimeout(this->{name}('
            'static_cast<const PwInternal_Request&>(request)), '
            'time_provider, timeout);'
        )
    output.write_line('}')
    output.write_line()

    output.write_line(f'[[nodiscard]] auto {name}(')
    write_params(f'{req}&& request')
    with output.indent():
        output.write_line(
            f'return ::pw::rpc2::WithTimeout(this->{name}('
            '::std::move(request)), time_provider, timeout);'
        )
    output.write_line('}')
    output.write_line()


def process_proto_file(
    proto_file: descriptor_pb2.FileDescriptorProto,
    all_files: Sequence[descriptor_pb2.FileDescriptorProto] = (),
) -> list[OutputFile]:
    """Generates the pwpb pw_rpc2 headers for a .proto file.

    Args:
      proto_file: The file to generate code for.
      all_files: The files it imports, directly or indirectly, which define
          the messages it uses. protoc passes these to the plugin.
    """
    return generate_headers(
        proto_file, PwpbCodeGenerator(proto_file, all_files)
    )
