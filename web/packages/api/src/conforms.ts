import schema from '../schema.json';

// A check of a value against the contract's JSON Schema, as far as the gateway's schema goes:
// objects with their members, lists, strings, integers, fixed values and choices among them.
// It is for tests and for a client that wants to know that what it was sent is what the
// contract says; the types of ./messages are what code is written against.

interface Node {
  $ref?: string;
  type?: string | string[];
  const?: unknown;
  oneOf?: Node[];
  anyOf?: Node[];
  properties?: Record<string, Node>;
  additionalProperties?: boolean;
  items?: Node;
  minimum?: number;
  maximum?: number;
}

type Definitions = Record<string, Node>;

function check(node: Node, value: unknown, definitions: Definitions): boolean {
  if (node.$ref !== undefined) {
    const name = node.$ref.slice(node.$ref.lastIndexOf('/') + 1);
    const definition = definitions[name];
    return definition !== undefined && check(definition, value, definitions);
  }
  if (node.const !== undefined) {
    return value === node.const;
  }
  const choices = node.anyOf ?? (node.properties === undefined ? node.oneOf : undefined);
  if (choices !== undefined) {
    return choices.some((choice) => check(choice, value, definitions));
  }
  const kinds = typeof node.type === 'string' ? [node.type] : (node.type ?? []);
  return kinds.some((kind) => {
    switch (kind) {
      case 'null':
        return value === null;
      case 'string':
        return typeof value === 'string';
      case 'boolean':
        return typeof value === 'boolean';
      case 'integer':
        return (
          typeof value === 'number' &&
          Number.isInteger(value) &&
          (node.minimum === undefined || value >= node.minimum) &&
          (node.maximum === undefined || value <= node.maximum)
        );
      case 'number':
        return typeof value === 'number';
      case 'array':
        return (
          Array.isArray(value) &&
          value.every((item) => node.items === undefined || check(node.items, item, definitions))
        );
      case 'object':
        return isObject(value) && members(node, value, definitions);
      default:
        return false;
    }
  });
}

function isObject(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null && !Array.isArray(value);
}

// Every member the message must have is there and is of its type; one that may be left out
// (the schema gives it `null` as a type) is of its type when it is there.
function members(node: Node, value: Record<string, unknown>, definitions: Definitions): boolean {
  return Object.entries(node.properties ?? {}).every(([name, member]) => {
    if (!(name in value)) {
      return mayBeLeftOut(member, definitions);
    }
    return check(member, value[name], definitions);
  });
}

function mayBeLeftOut(node: Node, definitions: Definitions): boolean {
  if (node.$ref !== undefined) {
    const definition = definitions[node.$ref.slice(node.$ref.lastIndexOf('/') + 1)];
    return definition !== undefined && mayBeLeftOut(definition, definitions);
  }
  if (node.anyOf !== undefined) {
    return node.anyOf.some((choice) => choice.type === 'null');
  }
  return Array.isArray(node.type) && node.type.includes('null');
}

/**
 * Whether `value` is a message the contract has for that direction: of a `type` there is, with
 * every member that must be there, each of its type. Members the contract does not have are
 * passed over, as the gateway passes them over.
 */
export function conforms(direction: 'client' | 'server', value: unknown): boolean {
  const root = schema[direction] as Node & { $defs?: Definitions };
  if (!isObject(value)) {
    return false;
  }
  const message = (root.oneOf ?? []).find(
    (each) => each.properties?.['type']?.const === value['type'],
  );
  return message !== undefined && members(message, value, root.$defs ?? {});
}

/**
 * Whether `value` is the body the contract has under `name` for an HTTP endpoint
 * (`'Markets'`, `'Instruments'`, …).
 */
export function conformsTo(name: keyof typeof schema.http, value: unknown): boolean {
  const root = schema.http[name] as Node & { $defs?: Definitions };
  return isObject(value) && members(root, value, root.$defs ?? {});
}
