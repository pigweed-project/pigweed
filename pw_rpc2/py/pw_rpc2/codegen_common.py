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
"""C++ code generation shared by the pw_rpc2 raw and pwpb protoc plugins.

Each plugin generates two headers for every .proto file:

- ``foo.<flavor>.rpc2.h``: the method descriptors, ``Client`` and
  ``Service<Impl>`` for every service in the file.
- ``foo.<flavor>_stubs.rpc2.h``: a stub service implementation to copy from.
  It is generated, but build rules do not put it on the include path.

All generated code refers to every name by its fully qualified name, since the
generated code is placed in namespaces derived from arbitrary proto packages.
"""

from __future__ import annotations

import abc
import dataclasses
import enum
import os
from typing import Iterable, Sequence

from google.protobuf import descriptor_pb2

from pw_codegen import OutputFile, cpp
from pw_protobuf.symbol_name_mapping import fix_cc_identifier
from pw_rpc2._descriptors import rpc_id


class RpcIdCollisionError(ValueError):
    """Raised when two services or two methods hash to the same ID."""


class ReservedNameError(ValueError):
    """Raised when a method name collides with a generated identifier."""


class MethodType(enum.Enum):
    """The four RPC method types, with their C++ enumerator names."""

    UNARY = 'kUnary'
    SERVER_STREAMING = 'kServerStreaming'
    CLIENT_STREAMING = 'kClientStreaming'
    BIDIRECTIONAL_STREAMING = 'kBidirectionalStreaming'

    @classmethod
    def from_descriptor(
        cls, method: descriptor_pb2.MethodDescriptorProto
    ) -> MethodType:
        if method.client_streaming and method.server_streaming:
            return cls.BIDIRECTIONAL_STREAMING
        if method.client_streaming:
            return cls.CLIENT_STREAMING
        if method.server_streaming:
            return cls.SERVER_STREAMING
        return cls.UNARY

    def cpp(self) -> str:
        """The fully qualified C++ enumerator for this method type."""
        return f'::pw::rpc2::MethodType::{self.value}'

    def description(self) -> str:
        return {
            MethodType.UNARY: 'Unary',
            MethodType.SERVER_STREAMING: 'Server streaming',
            MethodType.CLIENT_STREAMING: 'Client streaming',
            MethodType.BIDIRECTIONAL_STREAMING: 'Bidirectional streaming',
        }[self]


@dataclasses.dataclass(frozen=True)
class Method:
    """An RPC method, as needed for code generation."""

    name: str
    type: MethodType
    request_type: str  # Fully qualified proto name, e.g. ".pkg.Msg".
    response_type: str

    @property
    def cpp_name(self) -> str:
        return cpp.fix_identifier(self.name)

    @property
    def id(self) -> int:
        return rpc_id(self.name)

    @property
    def has_single_request(self) -> bool:
        """True if the method takes a single request (unary/server streaming).

        These methods reserve request buffers with
        `client.Method(max_message_size)` and copy from a `pw::ConstBuf` with
        `client.Method::Copy(buf)`.
        """
        return self.type in (MethodType.UNARY, MethodType.SERVER_STREAMING)


@dataclasses.dataclass(frozen=True)
class Service:
    """An RPC service, as needed for code generation."""

    name: str
    full_name: str  # Fully qualified proto name, without a leading dot.
    package: str
    methods: tuple[Method, ...]

    @property
    def cpp_name(self) -> str:
        return cpp.fix_identifier(self.name)

    @property
    def id(self) -> int:
        return rpc_id(self.full_name)


def services_in(
    proto_file: descriptor_pb2.FileDescriptorProto,
) -> list[Service]:
    """Lists the services declared in a .proto file."""
    package = proto_file.package
    return [
        Service(
            name=service.name,
            full_name=f'{package}.{service.name}' if package else service.name,
            package=package,
            methods=tuple(
                Method(
                    name=method.name,
                    type=MethodType.from_descriptor(method),
                    request_type=method.input_type,
                    response_type=method.output_type,
                )
                for method in service.method
            ),
        )
        for service in proto_file.service
    ]


def cpp_namespace(package: str, *subnamespaces: str) -> str:
    """Returns the C++ namespace (without leading ::) for a proto package."""
    # Match pw_protobuf's package namespace escaping (e.g. Message -> Message_).
    parts = [fix_cc_identifier(part) for part in package.split('.') if part]
    return '::'.join(parts + list(subnamespaces))


def hex_id(value: int) -> str:
    return f'0x{value:08x}'


def _check_ids(services: Sequence[Service]) -> None:
    """Checks that service IDs and each service's method IDs are unique."""
    seen_services: dict[int, Service] = {}
    for service in services:
        if service.id in seen_services:
            raise RpcIdCollisionError(
                f"Services '{seen_services[service.id].full_name}' and "
                f"'{service.full_name}' have the same service ID "
                f'({hex_id(service.id)}). Rename one of them.'
            )
        seen_services[service.id] = service

        seen_methods: dict[int, Method] = {}
        for method in service.methods:
            if method.id in seen_methods:
                raise RpcIdCollisionError(
                    f"Methods '{seen_methods[method.id].name}' and "
                    f"'{method.name}' in service '{service.full_name}' have "
                    f'the same method ID ({hex_id(method.id)}). Rename one of '
                    'them.'
                )
            seen_methods[method.id] = method


# Internal subnamespace and base classes of Client and TimeoutClient that
# provide `client.Method::Copy()`.
INTERNAL_NAMESPACE = 'pw_rpc2_internal'
COPY_METHODS = 'PwInternal_ClientCopyMethods'
TIMEOUT_COPY_METHODS = 'PwInternal_TimeoutClientCopyMethods'

# Identifiers that generated code declares in a service's namespace, which a
# method of the same name would conflict with. Internal identifiers in the
# generated classes are prefixed with `PwInternal_` or `kPwInternal_`.
# Names from base classes (e.g. ServiceClient, GeneratedServiceClient,
# GeneratedTimeoutClient, and pw::rpc2::Service) are not reserved because user
# methods may safely shadow them.
_RESERVED_NAMES = frozenset(
    [
        'Client',
        'Service',
        'TimeoutClient',
        INTERNAL_NAMESPACE,
    ]
)


def _generated_names(service: Service) -> dict[str, str]:
    """Maps each generated identifier to a description of what it is."""
    names = {name: 'a generated identifier' for name in _RESERVED_NAMES}
    names[f'{service.cpp_name}Service'] = 'the generated stub class'
    for method in service.methods:
        name = method.cpp_name
        names[f'{name}Future'] = f"the future type for method '{name}'"
        for prefix in ('HasMethod_', 'HasFuture_', 'Invoker_'):
            names[f'{prefix}{name}'] = f"generated for method '{name}'"
    return names


def _check_method_names(service: Service) -> None:
    """Checks that no method name collides with a generated identifier."""
    generated = _generated_names(service)
    seen: set[str] = set()

    for method in service.methods:
        name = method.cpp_name
        if name in seen:
            raise ReservedNameError(
                f"Method '{service.full_name}.{method.name}' has the same C++ "
                f"name '{name}' as another method."
            )
        seen.add(name)

        if 'PwInternal' in name:
            raise ReservedNameError(
                f"'{service.full_name}.{method.name}' is not a valid pw_rpc2 "
                f"method name: '{name}' contains reserved identifier "
                "'PwInternal'. Rename the method."
            )

        if name in generated:
            raise ReservedNameError(
                f"'{service.full_name}.{method.name}' is not a valid pw_rpc2 "
                f"method name: '{name}' is {generated[name]}. Rename the "
                'method.'
            )


def check_services(services: Sequence[Service]) -> None:
    """Validates a file's services. Raises ValueError if they are invalid."""
    _check_ids(services)
    for service in services:
        _check_method_names(service)


@dataclasses.dataclass(frozen=True)
class Param:
    type: str
    name: str

    def __str__(self) -> str:
        return f'{self.type} {self.name}'


@dataclasses.dataclass(frozen=True)
class ServerParams:
    """The (request or reader, writer) parameters of a server method."""

    first: Param
    second: Param

    def forward(self) -> str:
        return (
            f'::std::move({self.first.name}), ::std::move({self.second.name})'
        )


class CodeGenerator(abc.ABC):
    """Generates the C++ code for one flavor (raw or pwpb) of pw_rpc2."""

    def __init__(self, flavor: str) -> None:
        self.flavor = flavor

    @abc.abstractmethod
    def includes(self, services: Sequence[Service]) -> Iterable[str]:
        """Headers the main header needs in addition to the common ones."""

    @abc.abstractmethod
    def request_type(self, method: Method) -> str:
        """The fully qualified C++ request type of a method."""

    @abc.abstractmethod
    def response_type(self, method: Method) -> str:
        """The fully qualified C++ response type of a method."""

    @abc.abstractmethod
    def server_params(self, method: Method) -> ServerParams:
        """The parameters of a method's server implementation."""

    @abc.abstractmethod
    def write_client_method(self, output: OutputFile, method: Method) -> None:
        """Writes the Client member function for a method."""

    @abc.abstractmethod
    def write_timeout_client_method(
        self, output: OutputFile, method: Method
    ) -> None:
        """Writes the TimeoutClient member function for a method."""

    def service_namespace(self, service: Service) -> str:
        return flavor_namespace(service, self.flavor)


FLAVORS = ('raw', 'pwpb')


def flavor_namespace(service: Service, flavor: str) -> str:
    """The namespace of a service's generated code for a flavor."""
    return cpp_namespace(service.package, 'pw_rpc2', flavor, service.cpp_name)


CLIENT_BASE = '::pw::rpc2::internal::GeneratedServiceClient'
TIMEOUT_CLIENT_BASE = '::pw::rpc2::internal::GeneratedTimeoutClient'

_COMMON_INCLUDES = (
    '<array>',
    '<cstddef>',
    '<cstdint>',
    '<type_traits>',
    '<utility>',
    '"pw_rpc2/client.h"',
    '"pw_rpc2/internal/generated_service_client.h"',
    '"pw_rpc2/internal/method.h"',
    '"pw_rpc2/internal/method_info.h"',
    '"pw_rpc2/internal/method_invoker.h"',
    '"pw_rpc2/internal/service_info.h"',
    '"pw_rpc2/method_type.h"',
    '"pw_rpc2/reader.h"',
    '"pw_rpc2/service.h"',
    '"pw_rpc2/service_client.h"',
    '"pw_rpc2/timeout.h"',
    '"pw_rpc2/writer.h"',
)

_STUBS_INCLUDES = (
    '"pw_async2/context.h"',
    '"pw_async2/poll.h"',
)


def _write_preamble(
    output: OutputFile, proto_file: str, includes: Iterable[str]
) -> None:
    output.write_line(
        f'// Generated by the pw_rpc2 codegen from {proto_file}. DO NOT EDIT.'
    )
    output.write_line('// clang-format off')
    output.write_line('#pragma once')

    if include_lines := cpp.includes(includes):
        output.write_line()
        for line in include_lines:
            output.write_line(line)


def _write_method_tags(output: OutputFile, service: Service) -> None:
    """Writes the method tags, which identify methods in templates."""
    output.write_line(f'// Method tags for {service.full_name}.')
    for method in service.methods:
        name = method.cpp_name
        output.write_line()
        output.write_line(f'struct {name} final {{')
        with output.indent():
            output.write_line(f'{name}() = delete;')
        output.write_line('};')


def write_start_timeout_method(output: OutputFile, name: str) -> None:
    """Writes `Client::Method(timeout)` for a method with a request stream.

    The overload wraps `Client::Method()` in `pw::rpc2::WithTimeout`, so the
    future resolves to `kDeadlineExceeded` if the call cannot be started in
    time. The time provider defaults to the system clock.

    The call is qualified with `this->`, since a method may have the same name
    as a parameter (`timeout` or `time_provider`), which would hide it.
    """
    output.write_line(f'[[nodiscard]] auto {name}(')
    with output.indent(4):
        output.write_line('::pw::chrono::SystemClock::duration timeout,')
        output.write_line(
            '::pw::async2::TimeProvider<::pw::chrono::SystemClock>& '
            'time_provider ='
        )
        output.write_line('    ::pw::async2::GetSystemTimeProvider()) const {')
    with output.indent():
        output.write_line('return ::pw::rpc2::WithTimeout(')
        output.write_line(f'    this->{name}(), time_provider, timeout);')
    output.write_line('}')


def _timeout_wrap_helper(method_type: MethodType) -> str:
    return {
        MethodType.UNARY: 'WrapUnary',
        MethodType.SERVER_STREAMING: 'WrapServerStream',
        MethodType.CLIENT_STREAMING: 'WrapClientStream',
        MethodType.BIDIRECTIONAL_STREAMING: 'WrapBidiStream',
    }[method_type]


def write_timeout_start_methods(output: OutputFile, method: Method) -> None:
    """Writes `TimeoutClient::Method(...)` for a method with a request stream.

    Provides default-timeout, duration-override (keeping the client's time
    provider and stream timeouts), and duration+time_provider-override
    overloads.
    """
    name = method.cpp_name
    wrap = _timeout_wrap_helper(method.type)
    call_base = f'PwInternal_TimeoutClientBase::service_client().{name}()'

    output.write_line(f'[[nodiscard]] auto {name}() const {{')
    with output.indent():
        output.write_line(
            f'return PwInternal_TimeoutClientBase::{wrap}({call_base});'
        )
    output.write_line('}')
    output.write_line()

    output.write_line(f'[[nodiscard]] auto {name}(')
    with output.indent(4):
        output.write_line(
            '::pw::chrono::SystemClock::duration timeout) const {'
        )
    with output.indent():
        output.write_line(f'return PwInternal_TimeoutClientBase::{wrap}(')
        with output.indent(4):
            output.write_line(f'{call_base},')
            output.write_line('timeout);')
    output.write_line('}')
    output.write_line()

    output.write_line(f'[[nodiscard]] auto {name}(')
    with output.indent(4):
        output.write_line('::pw::chrono::SystemClock::duration timeout,')
        output.write_line(
            '::pw::async2::TimeProvider<::pw::chrono::SystemClock>& '
            'time_provider) const {'
        )
    with output.indent():
        output.write_line(f'return PwInternal_TimeoutClientBase::{wrap}(')
        with output.indent(4):
            output.write_line(f'{call_base},')
            output.write_line('timeout,')
            output.write_line('time_provider);')
    output.write_line('}')


def write_timeout_reserve_method(output: OutputFile, method: Method) -> None:
    """Writes `TimeoutClient::Method(max_message_size)` with default timeout."""
    name = method.cpp_name
    output.write_line('template <typename PwInternal_Size,')
    output.write_line(
        '          typename = ::pw::rpc2::internal::EnableIfMessageSize<'
    )
    output.write_line('              PwInternal_Size>>')
    output.write_line(f'[[nodiscard]] auto {name}(')
    with output.indent(4):
        output.write_line('PwInternal_Size max_message_size) const {')
    with output.indent():
        output.write_line(
            'return PwInternal_TimeoutClientBase::template WrapReserve<'
        )
        with output.indent(4):
            output.write_line(f'{method.type.cpp()}>(')
            output.write_line(
                f'PwInternal_TimeoutClientBase::service_client().{name}('
                'max_message_size));'
            )
    output.write_line('}')


def write_reserve_method(
    output: OutputFile, gen: CodeGenerator, method: Method
) -> None:
    """Writes `Client::Method(max_message_size)` for a single-request method.

    The size is a template parameter so that braced initializers, which cannot
    be deduced, select a message overload instead.
    """
    name = method.cpp_name
    resp = gen.response_type(method)
    if method.type is MethodType.UNARY:
        future = 'UnaryReserveFuture'
        reserve = 'ReserveUnary'
    else:
        future = 'ServerStreamReserveFuture'
        reserve = 'ReserveServerStream'

    output.write_line('template <typename PwInternal_Size,')
    output.write_line(
        '          typename = ::pw::rpc2::internal::EnableIfMessageSize<'
    )
    output.write_line('              PwInternal_Size>>')
    output.write_line(f'[[nodiscard]] ::pw::rpc2::{future}<')
    output.write_line(f'    {resp}>')
    output.write_line(f'{name}(PwInternal_Size max_message_size) const {{')
    with output.indent():
        output.write_line(f'return {CLIENT_BASE}::{reserve}<')
        with output.indent(4):
            output.write_line(f'{resp}>(')
            output.write_line(
                f'{hex_id(method.id)}, '
                '::pw::rpc2::internal::MessageSize(max_message_size));'
            )
    output.write_line('}')


def _write_method_info(
    output: OutputFile, gen: CodeGenerator, service: Service
) -> None:
    namespace = gen.service_namespace(service)
    for i, method in enumerate(service.methods):
        if i:
            output.write_line()
        output.write_line('template <>')
        output.write_line(
            f'struct MethodInfo<::{namespace}::{method.cpp_name}> {{'
        )
        with output.indent():
            output.write_line(
                'static constexpr ::std::uint32_t kServiceId = '
                f'{hex_id(service.id)};'
            )
            output.write_line(
                'static constexpr ::std::uint32_t kMethodId = '
                f'{hex_id(method.id)};'
            )
            output.write_line('static constexpr ::pw::rpc2::MethodType kType =')
            output.write_line(f'    {method.type.cpp()};')
            output.write_line(f'using Request = {gen.request_type(method)};')
            output.write_line(f'using Response = {gen.response_type(method)};')
        output.write_line('};')


def _write_client_forward_declarations(
    output: OutputFile, gen: CodeGenerator, services: Sequence[Service]
) -> None:
    """Declares the other flavors' clients, which ServiceInfo refers to."""
    for service in services:
        for flavor in FLAVORS:
            if flavor != gen.flavor:
                with cpp.namespace(output, flavor_namespace(service, flavor)):
                    output.write_line('class Client;')


def _write_service_info(
    output: OutputFile, gen: CodeGenerator, service: Service
) -> None:
    output.write_line('template <typename PwInternal_Impl>')
    output.write_line('struct ServiceInfo<')
    output.write_line(
        f'    ::{gen.service_namespace(service)}::Service<PwInternal_Impl>,'
    )
    output.write_line('    true> {')
    with output.indent():
        for flavor in FLAVORS:
            output.write_line(
                f'using {flavor.capitalize()}Client = '
                f'::{flavor_namespace(service, flavor)}::Client;'
            )
    output.write_line('};')


def _write_copy_methods(
    output: OutputFile, gen: CodeGenerator, service: Service
) -> None:
    """Writes the base of `Client` that provides `client.Method::Copy()`.

    For each unary and server streaming method, `ClientCopyMethods` aliases its
    `CopyMethod` base to the method's name. Lookup before `::` considers only
    types and namespaces, so `client.Method::Copy()` resolves to the type alias
    while `client.Method()` resolves to the member function.
    """
    namespace = gen.service_namespace(service)
    client = f'::{namespace}::Client'
    methods = [m for m in service.methods if m.has_single_request]

    def write_copy_method(
        prefix: str, method: Method, suffix: str, indent: int = 4
    ) -> None:
        template = (
            'UnaryCopyMethod'
            if method.type is MethodType.UNARY
            else 'ServerStreamCopyMethod'
        )
        output.write_line(f'{prefix}::pw::rpc2::internal::{template}<')
        with output.indent(indent):
            output.write_line(f'{client},')
            output.write_line(f'{hex_id(method.id)},')
            output.write_line(f'{gen.response_type(method)}>{suffix}')

    output.write_line('class Client;')
    with cpp.namespace(output, INTERNAL_NAMESPACE):
        output.write_line(
            '// Provides `client.Method::Copy(buf)` for unary and server '
            'streaming methods.'
        )
        output.write_line(f'class {COPY_METHODS}')
        for i, method in enumerate(methods):
            prefix = '    : public ' if i == 0 else '      public '
            suffix = ',' if i < len(methods) - 1 else ' {'
            write_copy_method(prefix, method, suffix, indent=10)
        output.write_line(' public:')
        with output.indent():
            output.write_line(
                '// These alias the classes that provide `Copy()`, not the '
                'method'
            )
            output.write_line(
                '// tags of the same names (e.g. `Client::Method` is not '
                '`Method`).'
            )
            for method in methods:
                write_copy_method(f'using {method.cpp_name} = ', method, ';')
        output.write_line()
        output.write_line(' protected:')
        with output.indent():
            output.write_line(f'constexpr {COPY_METHODS}() = default;')
            output.write_line(f'constexpr {COPY_METHODS}(')
            output.write_line(f'    const {COPY_METHODS}&) = default;')
            output.write_line(f'constexpr {COPY_METHODS}& operator=(')
            output.write_line(f'    const {COPY_METHODS}&) = default;')
        output.write_line('};')
    output.write_line()


def _write_timeout_copy_methods(
    output: OutputFile, gen: CodeGenerator, service: Service
) -> None:
    """Writes the base of `TimeoutClient` that provides `Method::Copy()`."""
    namespace = gen.service_namespace(service)
    client = f'::{namespace}::Client'
    timeout_client = f'::{namespace}::TimeoutClient'
    methods = [m for m in service.methods if m.has_single_request]

    def write_copy_method(
        prefix: str, method: Method, suffix: str, indent: int = 4
    ) -> None:
        template = (
            'UnaryTimeoutCopyMethod'
            if method.type is MethodType.UNARY
            else 'ServerStreamTimeoutCopyMethod'
        )
        output.write_line(f'{prefix}::pw::rpc2::internal::{template}<')
        with output.indent(indent):
            output.write_line(f'{timeout_client},')
            output.write_line(f'{client},')
            output.write_line(f'{hex_id(method.id)},')
            output.write_line(f'{gen.response_type(method)}>{suffix}')

    with cpp.namespace(output, INTERNAL_NAMESPACE):
        output.write_line(
            '// Provides `timeout_client.Method::Copy(buf)` for unary and '
            'server'
        )
        output.write_line('// streaming methods.')
        output.write_line(f'class {TIMEOUT_COPY_METHODS}')
        for i, method in enumerate(methods):
            prefix = '    : public ' if i == 0 else '      public '
            suffix = ',' if i < len(methods) - 1 else ' {'
            write_copy_method(prefix, method, suffix, indent=10)
        output.write_line(' public:')
        with output.indent():
            for method in methods:
                write_copy_method(f'using {method.cpp_name} = ', method, ';')
        output.write_line()
        output.write_line(' protected:')
        with output.indent():
            output.write_line(f'constexpr {TIMEOUT_COPY_METHODS}() = default;')
            output.write_line(f'constexpr {TIMEOUT_COPY_METHODS}(')
            output.write_line(f'    const {TIMEOUT_COPY_METHODS}&) = default;')
            output.write_line(f'constexpr {TIMEOUT_COPY_METHODS}& operator=(')
            output.write_line(f'    const {TIMEOUT_COPY_METHODS}&) = default;')
            output.write_line(f'constexpr {TIMEOUT_COPY_METHODS}(')
            output.write_line(
                f'    {TIMEOUT_COPY_METHODS}&&) noexcept = default;'
            )
            output.write_line(f'constexpr {TIMEOUT_COPY_METHODS}& operator=(')
            output.write_line(
                f'    {TIMEOUT_COPY_METHODS}&&) noexcept = default;'
            )
        output.write_line('};')
    output.write_line()


def _write_timeout_client(
    output: OutputFile, gen: CodeGenerator, service: Service
) -> None:
    has_copy_methods = any(m.has_single_request for m in service.methods)
    if has_copy_methods:
        _write_timeout_copy_methods(output, gen, service)
        output.write_line(
            f'class TimeoutClient final : public {TIMEOUT_CLIENT_BASE}<Client>,'
        )
        output.write_line(
            f'                            public {INTERNAL_NAMESPACE}::'
            f'{TIMEOUT_COPY_METHODS} {{'
        )
    else:
        output.write_line(
            f'class TimeoutClient final : public {TIMEOUT_CLIENT_BASE}<Client>'
            ' {'
        )
    output.write_line(' private:')
    with output.indent():
        output.write_line('using PwInternal_TimeoutClientBase =')
        output.write_line(f'    {TIMEOUT_CLIENT_BASE}<Client>;')
    output.write_line()
    output.write_line(' public:')
    with output.indent():
        output.write_line('constexpr TimeoutClient() = default;')
        output.write_line()
        output.write_line('TimeoutClient(')
        with output.indent(4):
            output.write_line('const ::pw::rpc2::Client& client,')
            output.write_line('const ::pw::rpc2::ClientTimeouts& timeouts,')
            output.write_line(
                '::pw::async2::TimeProvider<::pw::chrono::SystemClock>& '
                'time_provider ='
            )
            output.write_line('    ::pw::async2::GetSystemTimeProvider())')
            output.write_line(
                ': PwInternal_TimeoutClientBase('
                'Client(client), timeouts, time_provider) {}'
            )
        output.write_line()
        output.write_line('TimeoutClient(')
        with output.indent(4):
            output.write_line('const Client& client,')
            output.write_line('const ::pw::rpc2::ClientTimeouts& timeouts,')
            output.write_line(
                '::pw::async2::TimeProvider<::pw::chrono::SystemClock>& '
                'time_provider ='
            )
            output.write_line('    ::pw::async2::GetSystemTimeProvider())')
            output.write_line(
                ': PwInternal_TimeoutClientBase('
                'client, timeouts, time_provider) {}'
            )
        for method in service.methods:
            output.write_line()
            gen.write_timeout_client_method(output, method)
    output.write_line('};')


def _write_client(
    output: OutputFile, gen: CodeGenerator, service: Service
) -> None:
    has_copy_methods = any(m.has_single_request for m in service.methods)
    if has_copy_methods:
        _write_copy_methods(output, gen, service)
    output.write_line('class TimeoutClient;')
    output.write_line()
    if has_copy_methods:
        output.write_line(f'class Client final : public {CLIENT_BASE},')
        output.write_line(
            f'                     public {INTERNAL_NAMESPACE}::'
            f'{COPY_METHODS} {{'
        )
    else:
        output.write_line(f'class Client final : public {CLIENT_BASE} {{')
    output.write_line(' public:')
    with output.indent():
        output.write_line('using PwInternal_TimeoutClient = TimeoutClient;')
        output.write_line()
        output.write_line('constexpr Client() = default;')
        output.write_line()
        output.write_line('explicit Client(const ::pw::rpc2::Client& client)')
        output.write_line(
            f'    : {CLIENT_BASE}(client, {hex_id(service.id)}) {{}}'
        )
        for method in service.methods:
            output.write_line()
            gen.write_client_method(output, method)
    output.write_line('};')
    output.write_line()
    _write_timeout_client(output, gen, service)


def _write_invoker_selection(
    output: OutputFile, method: Method, method_info: str
) -> None:
    """Writes traits that select how Impl implements a method."""
    name = method.cpp_name
    future = f'{name}Future'

    output.write_line('template <typename T, typename = void>')
    output.write_line(f'struct HasMethod_{name} : ::std::false_type {{}};')
    output.write_line()
    output.write_line('template <typename T>')
    output.write_line(f'struct HasMethod_{name}<')
    with output.indent(4):
        output.write_line('T,')
        output.write_line(f'::std::void_t<decltype(&T::{name})>>')
        output.write_line(
            f': ::pw::rpc2::internal::IsMethodPointer<decltype(&T::{name})>'
            ' {};'
        )
    output.write_line()
    output.write_line('template <typename T, typename = void>')
    output.write_line(f'struct HasFuture_{name} : ::std::false_type {{}};')
    output.write_line()
    output.write_line('template <typename T>')
    output.write_line(f'struct HasFuture_{name}<')
    with output.indent(4):
        output.write_line('T,')
        output.write_line(f'::std::void_t<typename T::{future}>>')
        output.write_line(': ::std::true_type {};')
    output.write_line()
    output.write_line('template <typename T, typename = void>')
    output.write_line(f'struct Invoker_{name} {{')
    with output.indent():
        output.write_line('static_assert(')
        with output.indent(4):
            output.write_line('::pw::rpc2::internal::kAlwaysFalse<T>,')
            output.write_line(
                '"Service implementation must define either a member function "'
            )
            output.write_line(f"\"named '{name}' or a future type \"")
            output.write_line(f"\"named '{future}'\");")
    output.write_line('};')
    output.write_line()
    output.write_line('template <typename T>')
    output.write_line(f'struct Invoker_{name}<')
    with output.indent(4):
        output.write_line('T,')
        output.write_line(f'::std::enable_if_t<HasMethod_{name}<T>::value &&')
        output.write_line(f'                   HasFuture_{name}<T>::value>> {{')
    with output.indent():
        output.write_line('static_assert(')
        with output.indent(4):
            output.write_line('::pw::rpc2::internal::kAlwaysFalse<T>,')
            output.write_line(
                '"Service implementation must not define both a member '
                'function "'
            )
            output.write_line(f"\"named '{name}' and a future type \"")
            output.write_line(f"\"named '{future}'\");")
    output.write_line('};')
    output.write_line()
    output.write_line('template <typename T>')
    output.write_line(f'struct Invoker_{name}<')
    with output.indent(4):
        output.write_line('T,')
        output.write_line(f'::std::enable_if_t<HasMethod_{name}<T>::value &&')
        output.write_line(f'                   !HasFuture_{name}<T>::value>>')
        output.write_line(': ::pw::rpc2::internal::MethodInvokerFor<')
        with output.indent(6):
            output.write_line(f'&T::{name},')
            output.write_line(f'{method_info}> {{}};')
    output.write_line()
    output.write_line('template <typename T>')
    output.write_line(f'struct Invoker_{name}<')
    with output.indent(4):
        output.write_line('T,')
        output.write_line(f'::std::enable_if_t<!HasMethod_{name}<T>::value &&')
        output.write_line(f'                   HasFuture_{name}<T>::value>>')
        output.write_line(': ::pw::rpc2::internal::FutureMethodInvokerFor<')
        with output.indent(6):
            output.write_line(f'typename T::{future},')
            output.write_line(f'{method_info}> {{}};')


def _write_service(
    output: OutputFile, gen: CodeGenerator, service: Service
) -> None:
    namespace = gen.service_namespace(service)
    output.write_line(f'// Base class for {service.full_name} implementations.')
    output.write_line('//')
    output.write_line(
        '// For each method `Foo`, `Impl` must define either a member '
        'function `Foo`'
    )
    output.write_line(
        '// or a future type `FooFuture`, which is constructed from the '
        "method's"
    )
    output.write_line(
        '// arguments, optionally preceded by a reference to the service.'
    )
    output.write_line('template <typename PwInternal_Impl>')
    output.write_line('class Service : public ::pw::rpc2::Service {')
    if service.methods:
        output.write_line(' public:')
    with output.indent():
        if service.methods:
            output.write_line(
                '// Default implementations for `<Method>Future` types; '
                'hidden if'
            )
            output.write_line(
                '// `PwInternal_Impl` defines `<Method>()` as a member '
                'function.'
            )
        for i, method in enumerate(service.methods):
            if i:
                output.write_line()
            name = method.cpp_name
            params = gen.server_params(method)
            output.write_line(
                'template <typename PwInternal_ = PwInternal_Impl>'
            )
            output.write_line(f'typename PwInternal_::{name}Future {name}(')
            with output.indent(4):
                output.write_line(f'{params.first},')
                output.write_line(f'{params.second}) {{')
            with output.indent():
                output.write_line('return ::pw::rpc2::internal::CreateFuture<')
                with output.indent(4):
                    output.write_line(f'typename PwInternal_::{name}Future>(')
                    output.write_line(
                        f'PwInternal_Derived(), {params.forward()});'
                    )
            output.write_line('}')

    if service.methods:
        output.write_line()
    output.write_line(' protected:')
    with output.indent():
        output.write_line('constexpr Service()')
        output.write_line(
            f'    : ::pw::rpc2::Service({hex_id(service.id)}, '
            'kPwInternal_Methods) {}'
        )

    output.write_line()
    output.write_line(' private:')
    with output.indent():
        output.write_line(
            '// Identifies the generated base class to ServiceInfo.'
        )
        output.write_line(
            'friend class ::pw::rpc2::internal::ServiceInfoAccess;'
        )
        output.write_line()
        output.write_line('using PwInternal_GeneratedService = Service;')
        output.write_line()
        for i, method in enumerate(service.methods):
            if i:
                output.write_line()
            _write_invoker_selection(
                output, method, f'::{namespace}::{method.cpp_name}'
            )
        if service.methods:
            output.write_line()
        output.write_line('PwInternal_Impl& PwInternal_Derived() {')
        with output.indent():
            output.write_line('return static_cast<PwInternal_Impl&>(*this);')
        output.write_line('}')
        output.write_line()
        output.write_line(
            'static constexpr ::std::array<::pw::rpc2::internal::Method, '
            f'{len(service.methods)}>'
        )
        output.write_line('    kPwInternal_Methods = {')
        with output.indent(8):
            for method in service.methods:
                name = method.cpp_name
                output.write_line(f'Invoker_{name}<PwInternal_Impl>::')
                output.write_line(
                    '    template CreateMethod<PwInternal_Impl>(),'
                )
        output.write_line('    };')
    output.write_line('};')


def _write_stub(
    output: OutputFile, gen: CodeGenerator, service: Service
) -> None:
    impl = f'{service.cpp_name}Service'
    base = f'::{gen.service_namespace(service)}::Service<{impl}>'

    output.write_line(
        f'// Stub implementation of {service.full_name}. Copy this class to '
        'start an'
    )
    output.write_line('// implementation of the service.')
    output.write_line(f'class {impl}')
    output.write_line(f'    : public {base} {{')
    output.write_line(' public:')
    with output.indent():
        for i, method in enumerate(service.methods):
            name = method.cpp_name
            future = f'{name}Future'
            params = gen.server_params(method)
            if i:
                output.write_line()
            output.write_line(
                f'// {method.type.description()} RPC. Or implement as:'
            )
            output.write_line(f'//   SomeFuture {name}(')
            output.write_line(f'//       {params.first},')
            output.write_line(f'//       {params.second});')
            output.write_line(f'class {future} {{')
            output.write_line(' public:')
            with output.indent():
                output.write_line('using value_type = void;')
                output.write_line()
                output.write_line(f'{future}() = default;')
                output.write_line(f'{future}(')
                with output.indent(4):
                    output.write_line(f'{impl}& service,')
                    output.write_line(f'{params.first},')
                    output.write_line(f'{params.second});')
                output.write_line()
                output.write_line('bool is_pendable() const;')
                output.write_line('bool is_complete() const;')
                output.write_line(
                    '::pw::async2::Poll<> Pend(::pw::async2::Context& cx);'
                )
            output.write_line('};')
    output.write_line('};')


def header_name(proto_file: str, flavor: str) -> str:
    return f'{os.path.splitext(proto_file)[0]}.{flavor}.rpc2.h'


def stubs_header_name(proto_file: str, flavor: str) -> str:
    return f'{os.path.splitext(proto_file)[0]}.{flavor}_stubs.rpc2.h'


def generate_headers(
    proto_file: descriptor_pb2.FileDescriptorProto, gen: CodeGenerator
) -> list[OutputFile]:
    """Generates the main and stubs headers for a .proto file."""
    services = services_in(proto_file)
    check_services(services)

    main_name = header_name(proto_file.name, gen.flavor)
    header = OutputFile(main_name)
    _write_preamble(
        header,
        proto_file.name,
        [*_COMMON_INCLUDES, *gen.includes(services)] if services else [],
    )

    for service in services:
        with cpp.namespace(header, gen.service_namespace(service)):
            if service.methods:
                _write_method_tags(header, service)
                header.write_line()
            _write_client(header, gen, service)
            header.write_line()
            _write_service(header, gen, service)

    if services:
        _write_client_forward_declarations(header, gen, services)
        with cpp.namespace(header, 'pw::rpc2::internal'):
            for i, service in enumerate(services):
                if i:
                    header.write_line()
                _write_service_info(header, gen, service)
                if service.methods:
                    header.write_line()
                    _write_method_info(header, gen, service)

    stubs = OutputFile(stubs_header_name(proto_file.name, gen.flavor))
    _write_preamble(
        stubs,
        proto_file.name,
        [f'"{main_name}"', *(_STUBS_INCLUDES if services else [])],
    )
    for service in services:
        with cpp.namespace(stubs, gen.service_namespace(service)):
            _write_stub(stubs, gen, service)

    return [header, stubs]
