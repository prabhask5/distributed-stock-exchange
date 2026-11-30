import { App } from '../../web/app/src/app';

describe('App', () => {
  it('renders the application shell as the main landmark', () => {
    const tree = App();
    expect(tree.type).toBe('main');
  });
});
